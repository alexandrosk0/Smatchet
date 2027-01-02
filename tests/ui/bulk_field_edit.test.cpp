// bulk_field_edit.test.cpp — bucket-E, end to end on the real ticket grid (deterministic Jira fixture
// backend): the "Set <Field> for N rows..." bulk edit (docs/plans/bulk-edit-rows.md, P1).
//
// What this pins:
//   1. The cell context menu offers "Set Priority for 5 rows..." on a choice-field cell inside a selection
//      of two or more rows, and does not on a single-row selection, an unselected row or a field the bulk
//      edit cannot set (text).
//      It also offers the item on a cell range over two or more rows (the clicked column is the one set), and on the
//      typed fields (text, date), where the popup takes a typed value; the key cell's Copy / Copy link act on every
//      selected key.
//   2. Picking a value in the popup sends every row through the normal commit pipeline (one backend
//      UpdateIssueFields per row), the job ends Done with the expected Saved count, the summary toast is
//      pushed, the cells show the new value, and the visible selection is rebuilt by issue id after the
//      snapshot revision bump cleared it (KeepIssueIds).
//   3. More than 10 rows ask for the confirm step first (nothing is sent until Apply), and rows that are not
//      editable or already hold the value are listed as skipped and are not sent.
//   4. With the tracker unreachable the rows go to the offline queue and the job ends with Queued rows.
//   5. Quitting with rows still waiting hands them all to the teardown's offline-queue step without blocking the UI
//      thread for 100 ms (#2448); the queueing itself is pinned by the FieldEditPipelineService doctests.
//
// Drive: the real right-click menu, the real popup (type to filter, Enter to pick) and the real confirm button.
// The selection is set on the pane directly (RectSel.Rows, stamped with the grid's sort signature): that is the
// state a ctrl/shift-click on the ID column produces, without depending on that gesture's geometry.
//
// Needs the bulk-edit-rows fixture (12 issues, a priority catalog) named by SMATCHET_TEST_JIRA_BACKEND_FIXTURE;
// scripts/dev/test-ui-bulk-field-edit.sh generates it and sets the BulkFieldEdit filter. Skips cleanly without it.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "GridListEdit.h"
#include "CachedTicketTypes.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Config/CacheBackendKeyPure.h"
#include "Config/ConfigManager.h"
#include "DraftStore.h"
#include "FakeNetworkSwitch.h"
#include "FakeTrackerClient.h"
#include "FieldEditPipelineService.h" // UnsentFieldEdits (cleared after the shutdown hand-off case)
#include "GridPane.h"
#include "ISyncCache.h"
#include "LabelListCacheService.h"
#include "SmatchetGridUiSupport.h" // ComputeGridSortSignature
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"
#include "TicketGridModel.h"
#include "ToastHistoryTestHelpers.h"
#include "ToastPressTestHelpers.h"
#include "Ui/SmatchetOfflineQueueActionsUi.h"
#include "Ui/BulkFieldEditPure.h"
#include "Ui/KeptEditRows.h"
#include "Ui/SmatchetToast.h"
#include "UiTestWriteScope.h"
#include "../../Source/Core/src/SmatchetGridBulkCommit.h"
#include "../../Source/Core/src/Ui/SmatchetActiveProjectGridUi_Internal.h" // GridCellEditable, ActiveProjectDrawCtx
#include "two_tracker_panes.h"                                             // a GitHub pane beside the Jira one

#include "imgui.h"

#include <ghc/filesystem.hpp>
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

// A check whose failure must stop the test: later lines dereference what it guards.
#define BULK_REQUIRE(cond)                                                                                             \
    do {                                                                                                               \
        const bool bulkRequireOk_ = static_cast<bool>(cond);                                                           \
        IM_CHECK_NO_RET(bulkRequireOk_);                                                                               \
        if (!bulkRequireOk_) {                                                                                         \
            return;                                                                                                    \
        }                                                                                                              \
    } while (0)

namespace {

using smatchet::grid::bulk::BulkFieldEditJob;
using smatchet::grid::bulk::BulkRowState;
using smatchet::grid::bulk::BulkSummary;

const char* const kGridWindow = "Smatchet - Active Project";
const char* const kPriorityKey = "field:priority";
const char* const kSummaryKey = "field:summary";
const char* const kLabelsKey = "field:labels";
const char* const kDueKey = "field:duedate";
const char* const kIdKey = "id";
const char* const kStatusKey = "field:status";
const char* const kPriorityField = "priority";

TrackerField FieldWithId(const char* id) {
    TrackerField field;
    field.Id = id;
    return field;
}

const char* const kLabelsField = "labels";
constexpr int kFixtureRows = 12;

// True when the app was booted with the bulk-edit-rows fixture; otherwise logs a SKIP.
bool BulkFixtureActive(ImGuiTestContext* ctx) {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
    const char* fixture = std::getenv("SMATCHET_TEST_JIRA_BACKEND_FIXTURE");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    if (fixture != nullptr && std::strstr(fixture, "bulk-edit-rows") != nullptr) {
        return true;
    }
    ctx->LogInfo("SKIP: bulk-edit-rows fixture not active");
    return false;
}

// Steps frames until `done()` holds or `budget` frames have passed; returns the final verdict.
template <typename Done> bool StepUntil(ImGuiTestContext* ctx, int budget, Done done) {
    while (!done() && budget-- > 0) {
        ctx->Yield();
    }
    return done();
}

GridPane& Pane() { return g_ui.gridPanes.front(); }

// The primary pane's live TicketGrid table (its scrolling child is named "<window>/TicketGrid_<id>").
ImGuiTable* LiveTicketGrid() {
    ImGuiContext& g = *GImGui;
    for (int n = 0; n < g.Tables.GetMapSize(); ++n) {
        ImGuiTable* table = g.Tables.TryGetMapData(n);
        if (table == nullptr || table->InnerWindow == nullptr || table->OuterWindow == nullptr ||
            table->LastFrameActive < g.FrameCount - 1) {
            continue;
        }
        const ImGuiWindow* root = table->OuterWindow->RootWindow;
        if (std::strstr(table->InnerWindow->Name, "/TicketGrid_") != nullptr && root != nullptr &&
            std::strcmp(root->Name, kGridWindow) == 0) {
            return table;
        }
    }
    return nullptr;
}

const std::vector<std::string>& DrawnKeys() { return Pane().lastDrawnColumnKeys; }

int IndexOfKey(const std::string& key) {
    const std::vector<std::string>& keys = DrawnKeys();
    for (size_t i = 0; i < keys.size(); ++i) {
        if (keys[i] == key) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

// The view.* handlers hop to the UI thread and block on it, so they run on a worker while this test keeps
// stepping frames.
smatchet::cmd::CommandResult RunCommand(ImGuiTestContext* ctx, AppController* app, const std::string& name,
                                        const nlohmann::json& args, bool dryRun = false) {
    std::future<smatchet::cmd::CommandResult> pending = std::async(std::launch::async, [app, name, args, dryRun] {
        smatchet::cmd::CommandContext cmdCtx;
        cmdCtx.ConfirmedDestructive = true;
        cmdCtx.DryRun = dryRun;
        cmdCtx.Threading = app; // a real caller always carries it; this worker thread is not the UI thread
        return app->Commands().Dispatch(name, args, cmdCtx);
    });
    while (pending.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        ctx->Yield();
    }
    return pending.get();
}

bool WaitForConnectivity(ImGuiTestContext* ctx, AppController& app, TrackerConnectivityState want) {
    return StepUntil(ctx, 600, [&app, want]() {
        if (app.GetLastTrackerConnectivityState() == want) {
            return true;
        }
        app.RequestTrackerProbeNow();
        return false;
    });
}

// The pane's issue id at sort-order row `row`, "" when there is none.
std::string IdAtRow(int row) {
    GridPane& pane = Pane();
    if (!pane.ticketsSnapshot || row < 0 || static_cast<size_t>(row) >= pane.filteredIndices.size()) {
        return std::string();
    }
    const size_t ticketIdx = pane.filteredIndices[static_cast<size_t>(row)];
    return ticketIdx < pane.ticketsSnapshot->size() ? (*pane.ticketsSnapshot)[ticketIdx].id : std::string();
}

std::set<std::string> IdsAtRows(const std::set<int>& rows) {
    std::set<std::string> ids;
    for (int row : rows) {
        ids.insert(IdAtRow(row));
    }
    return ids;
}

std::string PriorityOf(AppController& app, const std::string& issueId) {
    const std::shared_ptr<const std::vector<CachedTicket>> tickets = app.GetActiveTicketsSnapshot();
    if (!tickets) {
        return std::string();
    }
    for (const CachedTicket& ticket : *tickets) {
        if (ticket.id == issueId) {
            return ticket.GetFieldValue(kPriorityField);
        }
    }
    return std::string();
}

// True when the cached priority is `name` (a row the fixture gave it, or one left alone) or `optionId` (a row the
// commit pipeline saved: it caches the picked option's id).
bool PriorityIs(AppController& app, const std::string& issueId, const char* name, const char* optionId) {
    const std::string value = PriorityOf(app, issueId);
    return value == name || value == optionId;
}

std::uint64_t CurrentSortSignature() {
    const GridPane& pane = Pane();
    return ComputeGridSortSignature(pane.cachedSortFingerprint, pane.snapshotRevision,
                                    pane.ticketsSnapshot ? pane.ticketsSnapshot->size() : 0);
}

// The whole-row selection an ID-column ctrl/shift-click produces, valid for the grid's current order.
void SelectRows(const std::set<int>& rows) {
    GridRectSelection& sel = Pane().gridState.RectSel;
    sel.ClearAll();
    sel.KeepIssueIds.clear();
    sel.KeepRows.clear();
    sel.Rows = rows;
    sel.PrimaryRow = rows.empty() ? -1 : *rows.begin();
    sel.SortSignature = CurrentSortSignature();
}

std::set<int> FirstRows(int count) {
    std::set<int> rows;
    for (int i = 0; i < count; ++i) {
        rows.insert(i);
    }
    return rows;
}

// Waits for sync, a reachable tracker, the priority catalog and a drawn grid that shows the priority and summary
// columns and all fixture rows.
bool PrepareGrid(ImGuiTestContext* ctx, AppController* app) {
    app->SyncWithBackend();
    if (!StepUntil(ctx, 600, [&] { return !app->IsSyncPendingOrActive(); })) {
        return false;
    }
    if (!WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable)) {
        return false;
    }
    if (app->FindFieldSnapshotById(kPriorityField) == nullptr) {
        app->RefreshFieldCatalog(ConfigManager::Load());
    }
    const std::shared_ptr<const TrackerField> priority = app->FindFieldSnapshotById(kPriorityField);
    if (priority == nullptr || priority->AllowedValueOptions.empty()) {
        return false;
    }
    ctx->SetRef(kGridWindow);
    const bool live = StepUntil(ctx, 600, [&] {
        g_ui.requestActiveProjectFocus = true;
        return LiveTicketGrid() != nullptr && !g_ui.gridPanes.empty() && !DrawnKeys().empty() &&
               Pane().ticketsSnapshot && static_cast<int>(Pane().ticketsSnapshot->size()) == kFixtureRows &&
               static_cast<int>(Pane().filteredIndices.size()) == kFixtureRows;
    });
    if (!live) {
        return false;
    }
    {
        // Always narrow the view to the columns the cases drive, so all of them sit inside the grid window (a view that
        // merely contains all three, behind other columns, still pushes labels past the right edge, where no click can
        // reach it).
        nlohmann::json fields = nlohmann::json::array();
        fields.push_back("priority");
        fields.push_back("summary");
        fields.push_back("labels");
        if (!RunCommand(ctx, app, "view.update", {{"fields", fields}}).Ok) {
            return false;
        }
        if (!StepUntil(ctx, 300, [] {
                return IndexOfKey(kPriorityKey) >= 0 && IndexOfKey(kSummaryKey) >= 0 && IndexOfKey(kLabelsKey) >= 0;
            })) {
            return false;
        }
    }
    ctx->Yield(10); // let the layout settle before any coordinate is read
    return LiveTicketGrid() != nullptr;
}

// Screen position of the middle of the cell (`columnKey`, sort-order `row`). The column gives x; y comes from the
// row's key-column item (labelled with the issue id), because the rendered row pitch is the widget height plus
// padding, not a constant a test can recompute.
bool CellCenter(ImGuiTestContext* ctx, const std::string& columnKey, int row, ImVec2* out) {
    ImGuiTable* table = LiveTicketGrid();
    const int index = IndexOfKey(columnKey);
    if (table == nullptr || index < 0 || index >= table->ColumnsCount) {
        return false;
    }
    const std::string id = IdAtRow(row);
    ImGuiTestItemList items;
    ctx->GatherItems(&items, (std::string("//") + kGridWindow).c_str(), 99);
    for (const ImGuiTestItemInfo& item : items) {
        if (id == item.DebugLabel && item.RectFull.Min.y >= table->InnerClipRect.Min.y &&
            item.RectFull.Max.y <= table->InnerClipRect.Max.y) {
            const ImGuiTableColumn& column = table->Columns[index];
            out->x = 0.5f * (column.MinX + column.MaxX);
            out->y = item.RectFull.GetCenter().y;
            // A column scrolled or clipped past the table's right edge has its middle off screen: a click there lands
            // on whatever is beside the grid, so report it instead of missing silently.
            return out->x >= table->InnerClipRect.Min.x && out->x <= table->InnerClipRect.Max.x;
        }
    }
    return false;
}

// Right-clicks a data cell and lets the cell menu finish appearing.
bool RightClickCell(ImGuiTestContext* ctx, const std::string& columnKey, int row) {
    // A summary toast from the last job sits over the right-hand columns and takes the click meant for the cell.
    SmatchetToastManager::Instance().DismissAllLive();
    ctx->PopupCloseAll();
    ctx->Yield(2);
    ImVec2 pos;
    if (!CellCenter(ctx, columnKey, row, &pos)) {
        IM_CHECK_NO_RET(false); // the cell is not on screen
        return false;
    }
    ctx->MouseMoveToPos(pos);
    ctx->Yield();
    ctx->MouseClick(ImGuiMouseButton_Right);
    ctx->Yield(3);
    return true;
}

std::string MenuItemRef(const char* fieldName, int rows) {
    return std::string("//$FOCUSED/") +
           SmatchetLocalization::Format("grid.bulk.menu_set", "Set %s for %d rows...", fieldName, rows);
}

// True when a right-click on (`columnKey`, `row`) offers the bulk-edit item for `rows` selected rows.
bool MenuOffersBulkItem(ImGuiTestContext* ctx, const std::string& columnKey, int row, const char* fieldName, int rows) {
    if (!RightClickCell(ctx, columnKey, row)) {
        return false;
    }
    const bool offered = ctx->ItemInfo(MenuItemRef(fieldName, rows).c_str(), ImGuiTestOpFlags_NoError).ID != 0;
    ctx->PopupCloseAll();
    ctx->Yield(2);
    return offered;
}

// Opens the popup through the menu (the selection must already be set) and returns once it is on screen.
bool OpenBulkPopup(ImGuiTestContext* ctx, const char* fieldName, int rows, int clickedRow,
                   const char* columnKey = kPriorityKey) {
    if (!RightClickCell(ctx, columnKey, clickedRow)) {
        return false;
    }
    const std::string ref = MenuItemRef(fieldName, rows);
    if (ctx->ItemInfo(ref.c_str(), ImGuiTestOpFlags_NoError).ID == 0) {
        IM_CHECK_NO_RET(false); // the menu item is missing
        ctx->PopupCloseAll();
        return false;
    }
    ctx->ItemClick(ref.c_str());
    ctx->Yield();
    const bool open =
        StepUntil(ctx, 60, [] { return g_ui.bulkEditPopupRequest.Active && !g_ui.bulkEditPopupRequest.OpenPending; });
    ctx->Yield(2);
    return open;
}

// Types `text` into the picker's filter and presses Enter on the first match.
void PickByTyping(ImGuiTestContext* ctx, const char* text) {
    ctx->KeyChars(text);
    ctx->Yield(2);
    ctx->KeyPress(ImGuiKey_Enter);
    ctx->Yield(3);
}

const BulkFieldEditJob* FindJob(std::uint64_t id) {
    const auto it = g_ui.bulkFieldEditJobs.find(id);
    return it == g_ui.bulkFieldEditJobs.end() ? nullptr : &it->second;
}

bool WaitJobDone(ImGuiTestContext* ctx, std::uint64_t id) {
    const bool done = StepUntil(ctx, 900, [id] {
        const BulkFieldEditJob* job = FindJob(id);
        return job != nullptr && smatchet::grid::bulk::Summarize(*job).Done;
    });
    // The grid reloads its rows after a job; a selection stamped before that reload no longer matches the order
    // and is dropped, so let the snapshot settle before a test selects rows again.
    std::uint64_t revision = Pane().snapshotRevision;
    int stableFrames = 0;
    for (int frame = 0; done && frame < 300 && stableFrames < 20; ++frame) {
        ctx->Yield();
        const std::uint64_t now = Pane().snapshotRevision;
        stableFrames = now == revision ? stableFrames + 1 : 0;
        revision = now;
    }
    return done;
}

smatchet_tests::FakeTrackerClient* FakeBackend(AppController& app) {
    const std::shared_ptr<ITrackerBackend> backend = app.BackendShared();
    return dynamic_cast<smatchet_tests::FakeTrackerClient*>(backend.get());
}

std::string BulkToastTitle(const char* fieldName) {
    return SmatchetLocalization::Format("grid.bulk.done_title", "Bulk edit: %s", fieldName);
}

// The first `count` sort-order rows, leaving out SMAT-12: an earlier case marks it not editable (an answer with no
// editable field stays with that one issue, whatever its type), and these cases want every selected row to save.
std::set<int> EditableRows(int count) {
    std::set<int> rows;
    for (int row = 0; row < kFixtureRows && static_cast<int>(rows.size()) < count; ++row) {
        if (IdAtRow(row) != "SMAT-12") {
            rows.insert(row);
        }
    }
    return rows;
}

// The cached labels of `issueId`, as the grid shows them.
std::set<std::string> LabelsOf(AppController& app, const std::string& issueId) {
    const std::shared_ptr<const std::vector<CachedTicket>> tickets = app.GetActiveTicketsSnapshot();
    std::set<std::string> out;
    if (!tickets) {
        return out;
    }
    for (const CachedTicket& ticket : *tickets) {
        if (ticket.id != issueId) {
            continue;
        }
        const std::string csv = ticket.GetFieldValue(kLabelsField);
        std::size_t start = 0;
        while (start <= csv.size()) {
            std::size_t comma = csv.find(',', start);
            if (comma == std::string::npos) {
                comma = csv.size();
            }
            std::string part = csv.substr(start, comma - start);
            const std::size_t first = part.find_first_not_of(' ');
            const std::size_t last = part.find_last_not_of(' ');
            if (first != std::string::npos) {
                out.insert(part.substr(first, last - first + 1));
            }
            start = comma + 1;
        }
    }
    return out;
}

// The values one recorded bulk call sent to the backend.
std::set<std::string> SentValues(const nlohmann::json& fields) {
    std::set<std::string> out;
    if (fields.is_object() && fields.contains("values") && fields["values"].is_array()) {
        for (const nlohmann::json& value : fields["values"]) {
            if (value.is_string()) {
                out.insert(value.get<std::string>());
            }
        }
    }
    return out;
}

// `holders` rows that carry `label` and `others` rows that do not, picked by what they hold so a sort saved in the
// profile cannot change the mix (SMAT-12 left out, as in EditableRows).
std::set<int> RowsByLabel(AppController& app, const std::string& label, int holders, int others) {
    std::set<int> rows;
    int haveHolders = 0;
    int haveOthers = 0;
    for (int row = 0; row < kFixtureRows; ++row) {
        const std::string id = IdAtRow(row);
        if (id.empty() || id == "SMAT-12") {
            continue;
        }
        const bool holds = LabelsOf(app, id).count(label) != 0;
        if (holds && haveHolders < holders) {
            rows.insert(row);
            ++haveHolders;
        } else if (!holds && haveOthers < others) {
            rows.insert(row);
            ++haveOthers;
        }
    }
    return rows;
}

// A button / radio of the open picker, addressed the way the app labels it (text + ### id).
std::string PopupItemRef(const char* key, const char* fallback, const char* id) {
    return std::string("//$FOCUSED/") + SmatchetLocalization::Label(key, fallback, id);
}

bool PopupItemExists(ImGuiTestContext* ctx, const std::string& ref) {
    return ctx->ItemInfo(ref.c_str(), ImGuiTestOpFlags_NoError).ID != 0;
}

// The item is drawn and is not disabled (an item that vanished is neither enabled nor disabled).
bool PopupItemEnabled(ImGuiTestContext* ctx, const std::string& ref) {
    const ImGuiTestItemInfo info = ctx->ItemInfo(ref.c_str(), ImGuiTestOpFlags_NoError);
    return info.ID != 0 && (info.ItemFlags & ImGuiItemFlags_Disabled) == 0;
}

bool PopupItemDisabled(ImGuiTestContext* ctx, const std::string& ref) {
    const ImGuiTestItemInfo info = ctx->ItemInfo(ref.c_str(), ImGuiTestOpFlags_NoError);
    return info.ID != 0 && (info.ItemFlags & ImGuiItemFlags_Disabled) != 0;
}

std::string AddModeRef() { return PopupItemRef("grid.bulk.mode_add", "Add", "bulk_mode_add"); }
std::string RemoveModeRef() { return PopupItemRef("grid.bulk.mode_remove", "Remove", "bulk_mode_remove"); }
std::string ReplaceModeRef() { return PopupItemRef("grid.bulk.mode_replace", "Replace", "bulk_mode_replace"); }
std::string PickApplyRef() { return PopupItemRef("grid.bulk.apply", "Apply", "bulk_pick_apply"); }
std::string PickCancelRef() { return PopupItemRef("grid.bulk.cancel", "Cancel", "bulk_pick_cancel"); }

// Everything a test needs to start from the same state: the grid is up and the popup request is idle.
struct Env {
    AppController* App = nullptr;
    smatchet_tests::FakeTrackerClient* Fake = nullptr;
};

bool Setup(ImGuiTestContext* ctx, Env* env) {
    if (!BulkFixtureActive(ctx)) {
        return false;
    }
    env->App = SmatchetActiveUiTestAppController();
    IM_CHECK_NO_RET(env->App != nullptr);
    if (env->App == nullptr) {
        return false;
    }
    env->Fake = FakeBackend(*env->App);
    IM_CHECK_NO_RET(env->Fake != nullptr);
    if (env->Fake == nullptr) {
        return false;
    }
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
    g_ui.bulkEditPopupRequest = BulkEditPopupRequest();
    // The fake tracker accepts an edit but keeps answering with the fixture's rows, so the change check (first after
    // two minutes, which a slow run reaches) would put the old values back in the middle of a test.
    g_ui.cfg.TicketChangeMonitorEnabled = false;
    const bool ready = PrepareGrid(ctx, env->App);
    IM_CHECK_NO_RET(ready);
    return ready;
}

// Narrows the view to status and summary, so the status cell stays where a click can reach it.
bool ShowStatusAndSummary(ImGuiTestContext* ctx, AppController* app) {
    nlohmann::json fields = nlohmann::json::array();
    fields.push_back("status");
    fields.push_back("summary");
    if (!RunCommand(ctx, app, "view.update", {{"fields", fields}}).Ok ||
        !StepUntil(ctx, 300, [] { return IndexOfKey(kStatusKey) >= 0 && IndexOfKey(kSummaryKey) >= 0; })) {
        return false;
    }
    ctx->Yield(10);
    return true;
}

// The pane that is made the focused one on every frame, while the Jira pane keeps the keyboard. Null: nothing is held.
const two_tracker::GitHubPane* g_heldPane = nullptr;

void HoldPaneFocusGuiFunc(ImGuiTestContext* /*ctx*/) {
    if (g_heldPane != nullptr) {
        g_heldPane->HoldFocusThisFrame();
    }
}

// Sets up the #2489 state: the Jira grid is in front with its status column, a GitHub pane exists beside it, and the
// Jira tracker answers "no transitions", so that a picker opened now asks it nothing yet.
bool SetupTwoTrackers(ImGuiTestContext* ctx, const Env& env, two_tracker::GitHubPane& gitHub) {
    env.Fake->SetSupportsIssueTransitions(false);
    if (!ShowStatusAndSummary(ctx, env.App) || !gitHub.Open(ctx, *env.App) || !gitHub.LoadCatalog(ctx, *env.App)) {
        return false;
    }
    ctx->WindowFocus((std::string("//") + kGridWindow).c_str());
    const std::string home = Pane().id;
    const bool front = StepUntil(ctx, 600, [&] {
        return g_ui.focusedPaneId == home && g_ui.cfg.TrackerType == "Jira" && LiveTicketGrid() != nullptr &&
               static_cast<int>(Pane().filteredIndices.size()) == kFixtureRows && !env.App->IsSyncPendingOrActive();
    });
    ctx->SetRef(kGridWindow);
    ctx->Yield(10);
    return front;
}

// Focuses the GitHub pane while the Jira pane stays in front, then lets the Jira tracker offer a move for `ids`.
bool FocusGitHubThenOfferMoves(ImGuiTestContext* ctx, const Env& env, const two_tracker::GitHubPane& gitHub,
                               const std::vector<std::string>& ids) {
    g_heldPane = &gitHub;
    const bool focused = StepUntil(ctx, 60, [&] {
        return g_ui.focusedPaneId == gitHub.Id() &&
               env.App->BackendShared()->Connectivity().GetTrackerType() == "GitHub";
    });
    TrackerFieldOption done;
    done.Id = "21";
    done.Value = "Done";
    for (const std::string& id : ids) {
        env.Fake->SetIssueTransitions(id, {done});
    }
    env.Fake->SetSupportsIssueTransitions(true);
    return focused;
}

} // namespace

// BulkFieldEdit/Menu_ItemShownForMultiRowSelectionOfABulkField: the item needs a selection of two or more rows that
// holds the clicked row, and a column the bulk edit can set (a choice field or a typed one).
static void RegisterMenuItemVisibility(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Menu_ItemShownForMultiRowSelectionOfABulkField");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);

        // Control: the five selected rows offer it on the priority cell of the middle row.
        SelectRows(FirstRows(5));
        IM_CHECK_NO_RET(MenuOffersBulkItem(ctx, kPriorityKey, 2, "Priority", 5));
        IM_CHECK_NO_RET(Pane().gridState.RectSel.Rows.size() == 5); // the right-click left the selection alone

        // Geometry control: the click lands on row 2 and no other row (selected {2,3} and {1,2} both offer it).
        SelectRows({2, 3});
        IM_CHECK_NO_RET(MenuOffersBulkItem(ctx, kPriorityKey, 2, "Priority", 2));
        SelectRows({1, 2});
        IM_CHECK_NO_RET(MenuOffersBulkItem(ctx, kPriorityKey, 2, "Priority", 2));

        // A single selected row: no item.
        SelectRows({2});
        IM_CHECK_NO_RET(!MenuOffersBulkItem(ctx, kPriorityKey, 2, "Priority", 1));

        // A text field (summary) is set by typing a value: the item is offered like any other field's.
        SelectRows(FirstRows(5));
        IM_CHECK_NO_RET(MenuOffersBulkItem(ctx, kSummaryKey, 2, "Summary", 5));

        // A click on a row outside the selection: no item.
        IM_CHECK_NO_RET(!MenuOffersBulkItem(ctx, kPriorityKey, 8, "Priority", 5));
        SelectRows({});
    };
}

// BulkFieldEdit/Pick_SavesEveryRowAndKeepsSelection: five rows, pick "Trivial" in the popup.
static void RegisterPickSavesEveryRow(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Pick_SavesEveryRowAndKeepsSelection");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SmatchetToastManager::Instance().ClearHistory();

        const std::set<int> rows = FirstRows(5);
        SelectRows(rows);
        const std::set<std::string> selectedIds = IdsAtRows(rows);
        IM_CHECK_NO_RET(selectedIds.size() == 5);
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        const std::uint64_t revisionBefore = Pane().snapshotRevision;
        const std::uint64_t jobId = g_ui.nextBulkJobId;
        std::set<std::string> otherIds;
        for (int row = 5; row < kFixtureRows; ++row) {
            otherIds.insert(IdAtRow(row));
        }
        std::vector<std::string> otherBefore;
        for (const std::string& id : otherIds) {
            otherBefore.push_back(PriorityOf(*env.App, id));
        }

        BULK_REQUIRE(OpenBulkPopup(ctx, "Priority", 5, 2));
        const BulkEditPopupRequest& req = g_ui.bulkEditPopupRequest;
        IM_CHECK_NO_RET(req.Active);
        IM_CHECK_NO_RET(req.Field.Id == kPriorityField);
        IM_CHECK_NO_RET(req.PaneId == Pane().id);
        IM_CHECK_NO_RET(std::set<std::string>(req.IssueIds.begin(), req.IssueIds.end()) == selectedIds);

        PickByTyping(ctx, "Triv");
        BULK_REQUIRE(FindJob(jobId) != nullptr); // five rows: no confirm step, the job started
        BULK_REQUIRE(WaitJobDone(ctx, jobId));
        const BulkFieldEditJob job = *FindJob(jobId);
        const BulkSummary summary = smatchet::grid::bulk::Summarize(job);
        IM_CHECK_NO_RET(summary.Total == 5);
        IM_CHECK_NO_RET(summary.Saved == 5);
        IM_CHECK_NO_RET(summary.Queued == 0);
        IM_CHECK_NO_RET(summary.Failed == 0);
        IM_CHECK_NO_RET(summary.Skipped == 0);
        std::set<std::string> jobIds;
        for (const auto& row : job.Rows) {
            jobIds.insert(row.IssueId);
        }
        IM_CHECK_NO_RET(jobIds == selectedIds);

        // Every row went through the normal commit pipeline: one backend update each, none for the others.
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 5);
        std::set<std::string> sentIds;
        for (std::size_t i = callsBefore; i < env.Fake->UpdateIssueFieldsCalls().size(); ++i) {
            const auto& call = env.Fake->UpdateIssueFieldsCalls()[i];
            sentIds.insert(call.IssueId);
            IM_CHECK_NO_RET(call.Fields.is_object() &&
                            call.Fields.contains("values")); // the picked value, one entry per row
        }
        IM_CHECK_NO_RET(sentIds == selectedIds);
        IM_CHECK_NO_RET(g_ui.queuedFieldEdits.empty());
        IM_CHECK_NO_RET(!g_ui.hasInFlightEdit);

        // The cells show the new value; the unselected rows are untouched.
        for (const std::string& id : selectedIds) {
            IM_CHECK_NO_RET(PriorityIs(*env.App, id, "Trivial", "5"));
        }
        std::size_t k = 0;
        for (const std::string& id : otherIds) {
            IM_CHECK_NO_RET(PriorityOf(*env.App, id) == otherBefore[k++]);
        }

        // One summary toast with the counts.
        const ToastHistoryEntry* toast = toast_ui_test::FindToastTitled(BulkToastTitle("Priority"));
        IM_CHECK_NO_RET(toast != nullptr);
        if (toast != nullptr) {
            IM_CHECK_NO_RET(toast->Message.find(SmatchetLocalization::Format("grid.bulk.n_saved", "%d saved", 5)) !=
                            std::string::npos);
        }

        // The first landed edit bumped the snapshot revision, which cleared the sort-order selection; the same five
        // issues are selected again, by id, in the new order.
        ctx->Yield(10);
        IM_CHECK_NO_RET(Pane().snapshotRevision != revisionBefore);
        const GridRectSelection& sel = Pane().gridState.RectSel;
        IM_CHECK_NO_RET(sel.Rows.size() == 5);
        IM_CHECK_NO_RET(IdsAtRows(sel.Rows) == selectedIds);
        IM_CHECK_NO_RET(sel.SortSignature == CurrentSortSignature());
        SelectRows({});
    };
}

// BulkFieldEdit/Over10Rows_ConfirmOfAClearOpensOnCancel (#3302): <clear> over twelve rows asks first, and Enter
// straight away in that confirm empties nothing. The confirm of a value opens on Apply.
static void RegisterConfirmOfClear(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Over10Rows_ConfirmOfAClearOpensOnCancel");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SelectRows(FirstRows(kFixtureRows));
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        const std::uint64_t jobId = g_ui.nextBulkJobId;
        const BulkEditPopupRequest& req = g_ui.bulkEditPopupRequest;

        BULK_REQUIRE(OpenBulkPopup(ctx, "Priority", kFixtureRows, 2));
        ctx->KeyPress(ImGuiKey_UpArrow); // the clear row is above the options
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(10);
        BULK_REQUIRE(req.Active && req.CurrentStage == BulkEditPopupRequest::Stage::Confirm);
        BULK_REQUIRE(req.PendingValues.empty());
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(20);
        IM_CHECK_NO_RET(!req.Active);
        IM_CHECK_NO_RET(FindJob(jobId) == nullptr);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore);

        // Remove empties a row that holds nothing but the removed label.
        std::string onlyLabel;
        for (const std::string& id : IdsAtRows(FirstRows(kFixtureRows))) {
            const std::set<std::string> labels = LabelsOf(*env.App, id);
            if (labels.size() == 1 && id != "SMAT-12") {
                onlyLabel = *labels.begin();
            }
        }
        BULK_REQUIRE(!onlyLabel.empty());
        BULK_REQUIRE(OpenBulkPopup(ctx, "Labels", kFixtureRows, 2, kLabelsKey));
        ctx->ItemClick(RemoveModeRef().c_str());
        ctx->Yield(2);
        PickByTyping(ctx, onlyLabel.c_str());
        BULK_REQUIRE(PopupItemExists(ctx, PickApplyRef()));
        ctx->ItemClick(PickApplyRef().c_str());
        ctx->Yield(10);
        BULK_REQUIRE(req.Active && req.CurrentStage == BulkEditPopupRequest::Stage::Confirm);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(20);
        IM_CHECK_NO_RET(!req.Active);
        IM_CHECK_NO_RET(FindJob(jobId) == nullptr);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore);

        BULK_REQUIRE(OpenBulkPopup(ctx, "Priority", kFixtureRows, 2));
        PickByTyping(ctx, "High");
        ctx->Yield(10);
        BULK_REQUIRE(req.Active && req.CurrentStage == BulkEditPopupRequest::Stage::Confirm);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));
        SelectRows({});
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// BulkFieldEdit/Over10Rows_ConfirmThenApplySkipsUneditableAndUnchanged: all twelve rows, pick "High".
static void RegisterConfirmStep(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Over10Rows_ConfirmThenApplySkipsUneditableAndUnchanged");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SmatchetToastManager::Instance().ClearHistory();

        const std::set<int> rows = FirstRows(kFixtureRows);
        SelectRows(rows);
        const std::set<std::string> selectedIds = IdsAtRows(rows);
        IM_CHECK_NO_RET(selectedIds.size() == static_cast<std::size_t>(kFixtureRows));

        // One row the tracker says is not editable (its editmeta lacks priority), and every row that already
        // holds "High": none of them is sent. The read-only answer has no editable field, so it stays with SMAT-12
        // and never narrows its project and type: the other rows keep saving.
        const std::string uneditableId = "SMAT-12";
        std::set<std::string> expectedSkipped;
        IM_CHECK_NO_RET(selectedIds.count(uneditableId) == 1 && PriorityOf(*env.App, uneditableId) != "High");
        env.Fake->SetIssueEditMetaSuccess(uneditableId, {{kPriorityField, false}});
        IM_CHECK_NO_RET(env.App->EnsureIssueEditMetaLoaded(uneditableId).has_value());
        IM_CHECK_NO_RET(!env.App->CanEditFieldForIssue(uneditableId, kPriorityField, nullptr));
        for (const std::string& id : selectedIds) {
            if (id == uneditableId || PriorityOf(*env.App, id) == "High") {
                expectedSkipped.insert(id);
            }
        }
        const int expectedSaved = kFixtureRows - static_cast<int>(expectedSkipped.size());
        IM_CHECK_NO_RET(expectedSaved > 0);

        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        const std::uint64_t jobId = g_ui.nextBulkJobId;
        BULK_REQUIRE(OpenBulkPopup(ctx, "Priority", kFixtureRows, 2));

        // The pick step already lists the rows it will skip, each with its reason.
        {
            const BulkEditPopupRequest& req = g_ui.bulkEditPopupRequest;
            IM_CHECK_NO_RET(req.Preview.Rows.size() == static_cast<std::size_t>(kFixtureRows));
            bool uneditableListed = false;
            for (const auto& row : req.Preview.Rows) {
                if (row.State == BulkRowState::Skipped && row.IssueId == uneditableId) {
                    uneditableListed = row.Message == SmatchetLocalization::T("grid.bulk.skip_not_editable",
                                                                              "not editable on this issue");
                }
            }
            IM_CHECK_NO_RET(uneditableListed);
        }

        PickByTyping(ctx, "High");

        // More than 10 rows: the confirm step is up and nothing was sent yet.
        {
            const BulkEditPopupRequest& req = g_ui.bulkEditPopupRequest;
            IM_CHECK_NO_RET(req.Active);
            IM_CHECK_NO_RET(req.CurrentStage == BulkEditPopupRequest::Stage::Confirm);
            IM_CHECK_NO_RET(FindJob(jobId) == nullptr);
            IM_CHECK_NO_RET(g_ui.nextBulkJobId == jobId);
            IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore);
            std::set<std::string> listed;
            for (const auto& row : req.Preview.Rows) {
                if (row.State == BulkRowState::Skipped) {
                    listed.insert(row.IssueId);
                }
            }
            IM_CHECK_NO_RET(listed == expectedSkipped);
            const BulkSummary preview = smatchet::grid::bulk::Summarize(req.Preview);
            IM_CHECK_NO_RET(preview.Remaining == expectedSaved);
            IM_CHECK_NO_RET(preview.Skipped == static_cast<int>(expectedSkipped.size()));
        }

        // Esc cancels the confirm step: nothing is sent, the rows stay selected, and the same pick brings it back.
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.bulkEditPopupRequest.Active);
        IM_CHECK_NO_RET(FindJob(jobId) == nullptr);
        IM_CHECK_NO_RET(IdsAtRows(Pane().gridState.RectSel.Rows) == selectedIds);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore);
        BULK_REQUIRE(OpenBulkPopup(ctx, "Priority", kFixtureRows, 2));
        PickByTyping(ctx, "High");
        BULK_REQUIRE(g_ui.bulkEditPopupRequest.CurrentStage == BulkEditPopupRequest::Stage::Confirm);

        const std::string applyRef =
            std::string("//$FOCUSED/") + SmatchetLocalization::Label("grid.bulk.apply", "Apply", "bulk_confirm_apply");
        IM_CHECK_NO_RET(ctx->ItemInfo(applyRef.c_str(), ImGuiTestOpFlags_NoError).ID != 0);
        SmatchetToastManager::Instance().DismissAllLive(); // the summary toast is then the only one on screen
        ctx->ItemClick(applyRef.c_str());
        ctx->Yield(2);
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));

        const BulkFieldEditJob job = *FindJob(jobId);
        const BulkSummary summary = smatchet::grid::bulk::Summarize(job);
        IM_CHECK_NO_RET(summary.Total == kFixtureRows);
        IM_CHECK_NO_RET(summary.Saved == expectedSaved);
        IM_CHECK_NO_RET(summary.Skipped == static_cast<int>(expectedSkipped.size()));
        IM_CHECK_NO_RET(summary.Failed == 0);
        std::set<std::string> skippedInJob;
        for (const auto& row : job.Rows) {
            if (row.State == BulkRowState::Skipped) {
                skippedInJob.insert(row.IssueId);
            }
        }
        IM_CHECK_NO_RET(skippedInJob == expectedSkipped);

        // Only the saved rows reached the backend.
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() ==
                        callsBefore + static_cast<std::size_t>(expectedSaved));
        for (std::size_t i = callsBefore; i < env.Fake->UpdateIssueFieldsCalls().size(); ++i) {
            IM_CHECK_NO_RET(expectedSkipped.count(env.Fake->UpdateIssueFieldsCalls()[i].IssueId) == 0);
        }
        for (const std::string& id : selectedIds) {
            // Every row but the uneditable one now holds "High"; the uneditable one kept its old value.
            IM_CHECK_NO_RET(PriorityIs(*env.App, id, "High", "2") == (id != uneditableId));
        }

        const ToastHistoryEntry* toast = toast_ui_test::FindToastTitled(BulkToastTitle("Priority"));
        IM_CHECK_NO_RET(toast != nullptr);
        if (toast != nullptr) {
            IM_CHECK_NO_RET(toast->Message.find(SmatchetLocalization::Format("grid.bulk.n_saved", "%d saved",
                                                                             expectedSaved)) != std::string::npos);
            IM_CHECK_NO_RET(toast->Message.find(SmatchetLocalization::Format(
                                "grid.bulk.n_skipped", "%d skipped", static_cast<int>(expectedSkipped.size()))) !=
                            std::string::npos);
            // The toast says which rows were skipped, so nobody has to open the log.
            IM_CHECK_NO_RET(toast->Message.find(SmatchetLocalization::T("grid.bulk.toast_skipped", "Skipped:")) !=
                            std::string::npos);
            for (const std::string& id : expectedSkipped) {
                IM_CHECK_NO_RET(toast->Message.find(id) != std::string::npos);
            }
            // It also names the issues that were saved.
            const std::string affected = smatchet::grid::bulk::BulkAffectedText(job, 10); // the toast's key cap
            IM_CHECK_NO_RET(!affected.empty());
            IM_CHECK_NO_RET(toast->Message.find(affected) != std::string::npos);
        }
        // A click on the toast opens the Notification Center.
        g_ui.showNotificationCenterWindow = false;
        IM_CHECK_NO_RET(toast_ui_test::ClickNewestUndoToast(ctx, "/body"));
        ctx->Yield(3);
        IM_CHECK_NO_RET(g_ui.showNotificationCenterWindow);
        g_ui.showNotificationCenterWindow = false;
        ctx->Yield(10);
        IM_CHECK_NO_RET(IdsAtRows(Pane().gridState.RectSel.Rows) == selectedIds);
        SelectRows({});
    };
}

// BulkFieldEdit/Offline_RowsQueueAndJobEndsQueued: the tracker is unreachable, so every row is saved to the offline
// queue instead of being sent, and the job reports them as queued.
static void RegisterOfflineQueues(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Offline_RowsQueueAndJobEndsQueued");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        BucketE::UiTestWriteScope writeScope; // the queue write must land: a rejected write would pass vacuously
        ctx->SetRef(kGridWindow);
        SmatchetToastManager::Instance().ClearHistory();

        const std::set<int> rows = FirstRows(3);
        SelectRows(rows);
        const std::set<std::string> selectedIds = IdsAtRows(rows);
        IM_CHECK_NO_RET(selectedIds.size() == 3);
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        const std::uint64_t jobId = g_ui.nextBulkJobId;

        // Open the popup while online (the menu needs no network), then take the tracker down and pick.
        BULK_REQUIRE(OpenBulkPopup(ctx, "Priority", 3, 1));
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *env.App, TrackerConnectivityState::TransportDown));
        PickByTyping(ctx, "Crit");
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));

        const BulkSummary summary = smatchet::grid::bulk::Summarize(*FindJob(jobId));
        IM_CHECK_NO_RET(summary.Total == 3);
        IM_CHECK_NO_RET(summary.Queued == 3);
        IM_CHECK_NO_RET(summary.Saved == 0);
        IM_CHECK_NO_RET(summary.Failed == 0);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore); // nothing reached the tracker

        // The three rows wait in the offline queue, one per issue.
        std::set<std::string> queuedIds;
        std::vector<std::int64_t> queuedRowIds;
        for (const PendingFieldEditRecord& rec : env.App->GetPendingFieldEdits()) {
            if (rec.FieldId == kPriorityField && selectedIds.count(rec.IssueKey) != 0) {
                queuedIds.insert(rec.IssueKey);
                queuedRowIds.push_back(rec.Id);
            }
        }
        // Never leak the rows into a retry or a later test.
        if (!queuedRowIds.empty()) {
            env.App->DeletePendingFieldEdits(queuedRowIds);
        }
        IM_CHECK_NO_RET(queuedIds == selectedIds);

        const ToastHistoryEntry* toast = toast_ui_test::FindToastTitled(BulkToastTitle("Priority"));
        IM_CHECK_NO_RET(toast != nullptr);
        if (toast != nullptr) {
            IM_CHECK_NO_RET(toast->Message.find(SmatchetLocalization::Format("grid.bulk.n_queued", "%d queued", 3)) !=
                            std::string::npos);
        }
        SelectRows({});
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *env.App, TrackerConnectivityState::AuthenticatedReachable));
    };
}

// BulkFieldEdit/Shutdown_UnsentRowsHandOffWithin100ms (#2448): a quit with a large job still waiting hands every row to
// AppController's teardown (which queues them offline after the worker join) on the UI thread in well under 100 ms,
// and leaves the grid queue empty. No SQLite runs here: the hand-off only builds the commit requests.
static void RegisterShutdownHandOff(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Shutdown_UnsentRowsHandOffWithin100ms");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));
        const std::shared_ptr<const TrackerField> priority = env.App->FindFieldSnapshotById(kPriorityField);
        BULK_REQUIRE(priority != nullptr);
        BULK_REQUIRE(Pane().ticketsSnapshot && !Pane().ticketsSnapshot->empty());

        // A 1,000-row job's worth of waiting rows (the fixture's issues, repeated), filled without yielding a frame
        // so the pump dispatches none of them.
        constexpr std::size_t kRows = 1000;
        const PendingActionTarget target = env.App->LatchPendingActionTarget();
        const std::vector<CachedTicket>& tickets = *Pane().ticketsSnapshot;
        for (std::size_t i = 0; i < kRows; ++i) {
            PendingFieldEdit edit;
            edit.IssueId = tickets[i % tickets.size()].id;
            edit.Field = *priority;
            edit.Values = {"High"};
            edit.Target = target;
            edit.BulkJobId = 1;
            g_ui.queuedFieldEdits.push_back(std::move(edit));
        }
        // The last one as an inline edit whose cell was refreshed while its editor was open.
        g_ui.queuedFieldEdits.back().OriginalValue = "opened on";
        g_ui.queuedFieldEdits.back().HasOriginalValue = true;
        g_ui.queuedFieldEdits.back().ReplacedValue = "refreshed to";
        g_ui.queuedFieldEdits.back().HasReplacedValue = true;

        const auto started = std::chrono::steady_clock::now();
        StashUnsentGridFieldEditsForShutdown(*env.App, g_ui);
        const long long elapsedMs = static_cast<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count());

        // Take the stash back: what arrived is checked here, and the test app's own teardown must not queue 1,000 rows
        // into the test cache.
        const UnsentFieldEdits handedOff = env.App->StashUnsentFieldEdits(UnsentFieldEdits());
        ctx->LogInfo("shutdown hand-off of %zu rows took %lld ms", kRows, elapsedMs);
        IM_CHECK_NO_RET(g_ui.queuedFieldEdits.empty());
        IM_CHECK_NO_RET(elapsedMs < 100);
        IM_CHECK_NO_RET(!handedOff.InFlightStarted); // nothing was in flight
        BULK_REQUIRE(handedOff.Waiting.size() == kRows);
        for (std::size_t i = 0; i < kRows; ++i) {
            const FieldEditCommitRequest& req = handedOff.Waiting[i];
            const bool sameRow = req.IssueId == tickets[i % tickets.size()].id && req.Field.Id == kPriorityField &&
                                 req.Values == std::vector<std::string>{"High"} && req.Target.PaneId == target.PaneId &&
                                 req.Target.BackendKey == target.BackendKey;
            IM_CHECK_NO_RET(sameRow); // every row, in the order it was waiting, bound to the pane it was made in
            if (!sameRow) {
                break;
            }
        }
        // The conflict base and the replaced value, which the audit log names, both arrive.
        IM_CHECK_NO_RET(!handedOff.Waiting.front().HasReplacedValue);
        const FieldEditCommitRequest& refreshed = handedOff.Waiting.back();
        IM_CHECK_NO_RET(refreshed.HasOriginalValue && refreshed.HasReplacedValue);
        IM_CHECK_STR_EQ_NO_RET(refreshed.OriginalValue.c_str(), "opened on");
        IM_CHECK_STR_EQ_NO_RET(refreshed.ReplacedValue.c_str(), "refreshed to");
    };
}

// BulkFieldEdit/BulkRequest_*: a tracker that writes one value to many issues in one request.
namespace {

struct PriorityPick {
    const char* Name;
    const char* OptionId;
    const char* Typed;
};

// `count` editable rows that do not hold `pick` yet, so that none is skipped as unchanged; earlier cases leave either
// value behind.
bool RowsToChange(AppController& app, std::size_t count, PriorityPick* pick, std::set<int>* rows) {
    const PriorityPick picks[] = {{"Trivial", "5", "Triv"}, {"High", "2", "High"}};
    for (const PriorityPick& candidate : picks) {
        rows->clear();
        for (const int row : EditableRows(kFixtureRows)) {
            if (rows->size() < count && !PriorityIs(app, IdAtRow(row), candidate.Name, candidate.OptionId)) {
                rows->insert(row);
            }
        }
        if (rows->size() == count) {
            *pick = candidate;
            return true;
        }
    }
    return false;
}

// Bulk requests are on for one test. The request waits for `Release`, so the test can look at a batch in flight.
struct HeldBulkRequest {
    ImGuiTestContext* Ctx;
    smatchet_tests::FakeTrackerClient* Fake;
    std::shared_ptr<std::atomic<bool>> Entered = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<std::atomic<bool>> Release = std::make_shared<std::atomic<bool>>(false);

    HeldBulkRequest(ImGuiTestContext* ctx, smatchet_tests::FakeTrackerClient* fake, TrackerBulkRowState state)
        : Ctx(ctx), Fake(fake) {
        Fake->BulkUpdateCalls.clear();
        Fake->BulkLimits.MinRows = 2;
        Fake->BulkLimits.MaxRows = 50;
        const std::shared_ptr<std::atomic<bool>> entered = Entered;
        const std::shared_ptr<std::atomic<bool>> release = Release;
        Fake->OnBulkUpdate = [entered, release, state](const std::vector<std::string>& ids,
                                                       const std::function<bool()>& shouldStop) {
            entered->store(true);
            for (int i = 0; i < 1000 && !release->load() && !(shouldStop && shouldStop()); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            return MakeTrackerBulkRows(ids, state,
                                       state == TrackerBulkRowState::Applied ? TrackerError::Ok()
                                                                             : TrackerErrorTransport("no answer"));
        };
    }
    ~HeldBulkRequest() {
        Release->store(true);
        StepUntil(Ctx, 900, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); });
        Fake->BulkLimits = TrackerBulkLimits();
    }
    HeldBulkRequest(const HeldBulkRequest&) = delete;
    HeldBulkRequest& operator=(const HeldBulkRequest&) = delete;
};

// A save ends with a refresh from the cache, and a new snapshot drops a planted selection: waits until none comes.
bool WaitForSettledGrid(ImGuiTestContext* ctx) {
    std::uint64_t signature = CurrentSortSignature();
    int framesSame = 0;
    return StepUntil(ctx, 600, [&] {
        const std::uint64_t now = CurrentSortSignature();
        framesSame = now == signature ? framesSame + 1 : 0;
        signature = now;
        return framesSame >= 30;
    });
}

int CellsSaving(const Env& env, const std::set<std::string>& ids) {
    const std::string backendKey = env.App->PaneCacheBackendKey(Pane().id);
    int saving = 0;
    for (const std::string& id : ids) {
        const auto it = g_ui.cellFeedbackByKey.find(CellWriteKey(backendKey, id, kPriorityField));
        saving += it != g_ui.cellFeedbackByKey.end() && it->second.State == CellWriteState::Saving ? 1 : 0;
    }
    return saving;
}

} // namespace

static void RegisterBulkRequest(ImGuiTestEngine* engine) {
    ImGuiTest* saved = IM_REGISTER_TEST(engine, "BulkFieldEdit", "BulkRequest_SavesTheRowsTogether");
    saved->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        PriorityPick pick = {};
        std::set<int> rows;
        BULK_REQUIRE(RowsToChange(*env.App, 4, &pick, &rows));
        SelectRows(rows);
        const std::set<std::string> ids = IdsAtRows(rows);
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        const std::uint64_t jobId = g_ui.nextBulkJobId;
        HeldBulkRequest held(ctx, env.Fake, TrackerBulkRowState::Applied);

        BULK_REQUIRE(OpenBulkPopup(ctx, "Priority", 4, *rows.begin()));
        PickByTyping(ctx, pick.Typed);
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(StepUntil(ctx, 600, [&held] { return held.Entered->load(); }));

        // Every row of the batch shows that it is being saved.
        IM_CHECK_NO_RET(g_ui.hasInFlightEdit);
        IM_CHECK_NO_RET(g_ui.inFlightBatch != nullptr && g_ui.inFlightBatch->size() == 4);
        IM_CHECK_EQ_NO_RET(CellsSaving(env, ids), 4);

        // A later edit of one of its cells waits for the whole batch, so it lands last.
        const std::shared_ptr<const TrackerField> priority = env.App->FindFieldSnapshotById(kPriorityField);
        BULK_REQUIRE(priority != nullptr);
        PendingFieldEdit later;
        later.IssueId = *ids.begin();
        later.Field = *priority;
        later.Values = {"3"};
        later.Target = env.App->LatchPendingActionTarget();
        g_ui.queuedFieldEdits.push_back(later);
        ctx->Yield(5);
        IM_CHECK_EQ_NO_RET(g_ui.queuedFieldEdits.size(), static_cast<std::size_t>(1));
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore);

        held.Release->store(true);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));
        IM_CHECK_NO_RET(g_ui.inFlightBatch == nullptr);
        const BulkSummary summary = smatchet::grid::bulk::Summarize(*FindJob(jobId));
        IM_CHECK_EQ_NO_RET(summary.Saved, 4);
        BULK_REQUIRE(env.Fake->BulkUpdateCalls.size() == 1);
        const std::vector<std::string>& sent = env.Fake->BulkUpdateCalls.front();
        IM_CHECK_NO_RET(std::set<std::string>(sent.begin(), sent.end()) == ids);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 1); // the later edit only
        for (const std::string& id : ids) {
            if (id != later.IssueId) {
                IM_CHECK_NO_RET(PriorityIs(*env.App, id, pick.Name, pick.OptionId));
            }
        }
        IM_CHECK_NO_RET(!PriorityIs(*env.App, later.IssueId, pick.Name, pick.OptionId));
        SelectRows({});
    };

    ImGuiTest* unconfirmed = IM_REGISTER_TEST(engine, "BulkFieldEdit", "BulkRequest_UnconfirmedRowsAreAWarning");
    unconfirmed->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SmatchetToastManager::Instance().ClearHistory();
        PriorityPick pick = {};
        std::set<int> rows;
        BULK_REQUIRE(RowsToChange(*env.App, 3, &pick, &rows));
        SelectRows(rows);
        const std::set<std::string> ids = IdsAtRows(rows);
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        const std::size_t queuedBefore = env.App->GetPendingFieldEdits().size();
        const std::uint64_t jobId = g_ui.nextBulkJobId;
        HeldBulkRequest held(ctx, env.Fake, TrackerBulkRowState::Unknown);
        held.Release->store(true);

        BULK_REQUIRE(OpenBulkPopup(ctx, "Priority", 3, *rows.begin()));
        PickByTyping(ctx, pick.Typed);
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));
        const BulkSummary summary = smatchet::grid::bulk::Summarize(*FindJob(jobId));
        IM_CHECK_EQ_NO_RET(summary.Unconfirmed, 3);
        IM_CHECK_EQ_NO_RET(summary.Failed, 0);

        // Not sent again, not queued, and the cells keep the value the tracker last confirmed.
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore);
        IM_CHECK_NO_RET(env.App->GetPendingFieldEdits().size() == queuedBefore);
        for (const std::string& id : ids) {
            IM_CHECK_NO_RET(!PriorityIs(*env.App, id, pick.Name, pick.OptionId));
        }

        const ToastHistoryEntry* toast = toast_ui_test::FindToastTitled(BulkToastTitle("Priority"));
        BULK_REQUIRE(toast != nullptr);
        IM_CHECK_NO_RET(toast->Type == ToastType::Warning);
        IM_CHECK_NO_RET(toast->Message.find(SmatchetLocalization::Format("grid.bulk.n_unconfirmed", "%d not confirmed",
                                                                         3)) != std::string::npos);
        BULK_REQUIRE(static_cast<bool>(toast->RowAction));
        const ToastRowAction selectRows = toast->RowAction;
        SelectRows({});
        selectRows();
        ctx->Yield(5);
        IM_CHECK_NO_RET(IdsAtRows(Pane().gridState.RectSel.Rows) == ids);
        SelectRows({});
    };

    ImGuiTest* quit = IM_REGISTER_TEST(engine, "BulkFieldEdit", "BulkRequest_QuitBeforeItStartsHandsOffEveryRow");
    quit->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));
        const std::shared_ptr<const TrackerField> priority = env.App->FindFieldSnapshotById(kPriorityField);
        BULK_REQUIRE(priority != nullptr);
        BULK_REQUIRE(Pane().ticketsSnapshot && Pane().ticketsSnapshot->size() >= 3);

        // A batch whose worker has not begun, planted without yielding a frame.
        std::vector<PendingFieldEdit> batch;
        for (std::size_t i = 0; i < 3; ++i) {
            PendingFieldEdit edit;
            edit.IssueId = (*Pane().ticketsSnapshot)[i].id;
            edit.Field = *priority;
            edit.Values = {"High"};
            edit.Target = env.App->LatchPendingActionTarget();
            edit.BulkJobId = 1;
            batch.push_back(std::move(edit));
        }
        const auto rows = std::make_shared<const std::vector<PendingFieldEdit>>(std::move(batch));
        g_ui.hasInFlightEdit = true;
        g_ui.inFlightBatch = rows;
        g_ui.inFlightCommitStarted = std::make_shared<std::atomic<bool>>(false);
        StashUnsentGridFieldEditsForShutdown(*env.App, g_ui);
        const UnsentFieldEdits handedOff = env.App->StashUnsentFieldEdits(UnsentFieldEdits());
        g_ui.hasInFlightEdit = false;

        IM_CHECK_NO_RET(g_ui.inFlightBatch == nullptr);
        BULK_REQUIRE(handedOff.InFlightStarted != nullptr);
        IM_CHECK_NO_RET(!handedOff.InFlightStarted->load());
        BULK_REQUIRE(handedOff.InFlight.size() == rows->size());
        for (std::size_t i = 0; i < rows->size(); ++i) {
            IM_CHECK_STR_EQ_NO_RET(handedOff.InFlight[i].IssueId.c_str(), (*rows)[i].IssueId.c_str());
            IM_CHECK_NO_RET(handedOff.InFlight[i].Values == std::vector<std::string>{"High"});
        }
    };
}

// The rules of the batch that need no request: planted state, looked at without yielding a frame.
static void RegisterBulkRequestRules(ImGuiTestEngine* engine) {
    ImGuiTest* run = IM_REGISTER_TEST(engine, "BulkFieldEdit", "BulkRequest_TakesOnlyTheRowsThatBelongTogether");
    run->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));
        const std::shared_ptr<const TrackerField> priority = env.App->FindFieldSnapshotById(kPriorityField);
        BULK_REQUIRE(priority != nullptr);
        const PendingActionTarget target = env.App->LatchPendingActionTarget();
        const auto edit = [&](int n, std::uint64_t job, const char* value) {
            PendingFieldEdit one;
            one.IssueId = "RUN-" + std::to_string(n);
            one.Field = *priority;
            one.Values = {value};
            one.Target = target;
            one.BulkJobId = job;
            return one;
        };
        const auto taken = [&env](std::vector<PendingFieldEdit> waiting) {
            const std::size_t total = waiting.size();
            g_ui.queuedFieldEdits.assign(waiting.begin(), waiting.end());
            const std::size_t count = smatchet::grid::commit::TakeBulkRun(*env.App, g_ui).size();
            const bool restIsThere = g_ui.queuedFieldEdits.size() == total - count;
            g_ui.queuedFieldEdits.clear();
            return restIsThere ? static_cast<int>(count) : -1;
        };
        env.Fake->BulkLimits.MinRows = 2;
        env.Fake->BulkLimits.MaxRows = 3;
        IM_CHECK_EQ_NO_RET(taken({edit(1, 7, "2"), edit(2, 7, "2"), edit(3, 7, "2"), edit(4, 7, "2")}), 3);
        IM_CHECK_EQ_NO_RET(taken({edit(1, 7, "2"), edit(2, 7, "2"), edit(3, 7, "5")}), 2);
        IM_CHECK_EQ_NO_RET(taken({edit(1, 7, "2"), edit(2, 8, "2")}), 0);
        IM_CHECK_EQ_NO_RET(taken({edit(1, 0, "2"), edit(2, 0, "2")}), 0); // two single edits
        IM_CHECK_EQ_NO_RET(taken({edit(1, 7, "2")}), 0);
        std::vector<PendingFieldEdit> undo = {edit(1, 7, "2"), edit(2, 7, "2")};
        for (PendingFieldEdit& one : undo) {
            one.IsUndo = true;
        }
        IM_CHECK_EQ_NO_RET(taken(undo), 0);
        env.Fake->BulkLimits = TrackerBulkLimits();
        IM_CHECK_EQ_NO_RET(taken({edit(1, 7, "2"), edit(2, 7, "2")}), 0); // a tracker without bulk requests
    };

    ImGuiTest* threw = IM_REGISTER_TEST(engine, "BulkFieldEdit", "BulkRequest_ARowWhoseResultCannotBeAppliedIsSettled");
    threw->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        PendingFieldEdit edit;
        edit.IssueId = "THREW-1";
        edit.Field = FieldWithId(kPriorityField);
        edit.BulkJobId = g_ui.nextBulkJobId++;
        BulkFieldEditJob job;
        job.Id = edit.BulkJobId;
        job.Rows.resize(2); // the second row stays pending, so no summary toast is shown
        job.Rows[0].IssueId = edit.IssueId;
        job.Rows[1].IssueId = "THREW-2";
        g_ui.bulkFieldEditJobs[job.Id] = job;
        smatchet::grid::undo::Entry entry;
        entry.PaneId = "no-such-pane";
        smatchet::grid::undo::CellChange change;
        change.IssueId = edit.IssueId;
        change.FieldId = edit.Field->Id;
        entry.Changes.push_back(change);
        edit.UndoEntryId = g_ui.gridUndo.Push(std::move(entry));
        smatchet::grid::commit::SetSavingBadge(g_ui, edit);

        FieldEditCommitResult result;
        result.CommitKind = FieldEditCommitResult::Kind::SavedOnline;
        smatchet::grid::commit::ReportApplyThrew(g_ui, edit, result);

        IM_CHECK_NO_RET(FindJob(job.Id)->Rows[0].State == BulkRowState::Saved); // the tracker did take it
        IM_CHECK_NO_RET(!g_ui.gridUndo.Contains(edit.UndoEntryId));
        const std::string key = CellWriteKey(edit.Target.BackendKey, edit.IssueId, edit.Field->Id);
        IM_CHECK_NO_RET(g_ui.cellFeedbackByKey[key].State == CellWriteState::Error);
        g_ui.cellFeedbackByKey.erase(key);
        g_ui.bulkFieldEditJobs.erase(job.Id);
    };

    ImGuiTest* undo = IM_REGISTER_TEST(engine, "BulkFieldEdit", "BulkRequest_UndoTakesOnlyTheRowsThatAreApplied");
    undo->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        for (const bool allApplied : {false, true}) {
            PriorityPick pick = {};
            std::set<int> rows;
            BULK_REQUIRE(WaitForSettledGrid(ctx));
            BULK_REQUIRE(RowsToChange(*env.App, 2, &pick, &rows));
            SelectRows(rows);
            const std::set<std::string> ids = IdsAtRows(rows);
            const std::uint64_t jobId = g_ui.nextBulkJobId;
            BULK_REQUIRE(OpenBulkPopup(ctx, "Priority", 2, *rows.begin()));
            PickByTyping(ctx, pick.Typed);
            BULK_REQUIRE(FindJob(jobId) != nullptr);
            BULK_REQUIRE(WaitJobDone(ctx, jobId));
            BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));

            // The same cells in a newer batch that is out: the first row's result is applied, the second's maybe not.
            std::vector<PendingFieldEdit> batch;
            for (const std::string& id : ids) {
                PendingFieldEdit edit;
                edit.IssueId = id;
                edit.Field = FieldWithId(kPriorityField);
                edit.Target = env.App->LatchPendingActionTarget();
                batch.push_back(std::move(edit));
            }
            g_ui.inFlightBatchApplied = {1, static_cast<char>(allApplied ? 1 : 0)};
            g_ui.inFlightBatch = std::make_shared<const std::vector<PendingFieldEdit>>(std::move(batch));
            g_ui.inFlightEdit = PendingFieldEdit();
            g_ui.hasInFlightEdit = true;
            UndoNewestGridEntry(*env.App, g_ui, Pane().id);
            std::set<std::string> undone;
            for (const PendingFieldEdit& edit : g_ui.queuedFieldEdits) {
                undone.insert(edit.IssueId);
            }
            g_ui.hasInFlightEdit = false;
            g_ui.inFlightBatch.reset();
            g_ui.inFlightBatchApplied.clear();
            // A row that is still out keeps its newer value: undoing the older one would replace it.
            IM_CHECK_NO_RET(undone == (allApplied ? ids : std::set<std::string>{*ids.begin()}));
            BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));
            for (const std::string& id : ids) {
                IM_CHECK_NO_RET(PriorityIs(*env.App, id, pick.Name, pick.OptionId) == (undone.count(id) == 0));
            }
            SelectRows({});
        }
    };
}

// What a batch leaves behind when it goes wrong: the queued rows' bases, and a grid that still saves.
static void RegisterBulkRequestFailures(ImGuiTestEngine* engine) {
    ImGuiTest* bases = IM_REGISTER_TEST(engine, "BulkFieldEdit", "BulkRequest_QueuedRowsKeepTheirOwnConflictBase");
    bases->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));
        const std::shared_ptr<const TrackerField> priority = env.App->FindFieldSnapshotById(kPriorityField);
        BULK_REQUIRE(priority != nullptr);
        PriorityPick pick = {};
        std::set<int> rows;
        BULK_REQUIRE(RowsToChange(*env.App, 3, &pick, &rows));
        const std::set<std::string> ids = IdsAtRows(rows);
        HeldBulkRequest held(ctx, env.Fake, TrackerBulkRowState::NotApplied);

        BulkFieldEditJob job;
        job.Id = g_ui.nextBulkJobId++;
        job.PaneId = Pane().id;
        job.Field = *priority;
        for (const std::string& id : ids) {
            smatchet::grid::bulk::BulkRow row;
            row.IssueId = id;
            job.Rows.push_back(row);
            PendingFieldEdit edit;
            edit.IssueId = id;
            edit.Field = *priority;
            edit.Values = {pick.OptionId};
            edit.OriginalValue = "base of " + id;
            edit.HasOriginalValue = true;
            edit.Target = env.App->LatchPendingActionTarget();
            edit.BulkJobId = job.Id;
            g_ui.queuedFieldEdits.push_back(std::move(edit));
        }
        g_ui.bulkFieldEditJobs[job.Id] = job;
        BULK_REQUIRE(StepUntil(ctx, 600, [&held] { return held.Entered->load(); }));
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        held.Release->store(true);
        BULK_REQUIRE(WaitJobDone(ctx, job.Id));

        std::map<std::string, std::string> baseById;
        std::vector<std::int64_t> queuedRowIds;
        for (const PendingFieldEditRecord& rec : env.App->GetPendingFieldEdits()) {
            if (rec.FieldId == kPriorityField && ids.count(rec.IssueKey) != 0) {
                baseById[rec.IssueKey] = rec.HasOriginalValue ? rec.OriginalValue : std::string("no base");
                queuedRowIds.push_back(rec.Id);
            }
        }
        if (!queuedRowIds.empty()) { // never replayed into a later test
            env.App->DeletePendingFieldEdits(queuedRowIds);
        }
        IM_CHECK_EQ_NO_RET(env.Fake->BulkUpdateCalls.size(), static_cast<std::size_t>(1));
        IM_CHECK_EQ_NO_RET(smatchet::grid::bulk::Summarize(*FindJob(job.Id)).Queued, 3);
        IM_CHECK_EQ_NO_RET(baseById.size(), ids.size());
        for (const std::pair<const std::string, std::string>& one : baseById) {
            IM_CHECK_STR_EQ_NO_RET(one.second.c_str(), ("base of " + one.first).c_str());
        }
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *env.App, TrackerConnectivityState::AuthenticatedReachable));
    };

    ImGuiTest* broken = IM_REGISTER_TEST(engine, "BulkFieldEdit", "BulkRequest_AFailingStepStillSettlesEveryRow");
    broken->TestFunc = [](ImGuiTestContext* ctx) {
        using smatchet::grid::commit::CommitStep;
        using smatchet::grid::commit::FailCommitsAtForTest;
        struct NoMoreFailures {
            ~NoMoreFailures() { FailCommitsAtForTest(CommitStep::None); }
        };
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));
        const std::shared_ptr<const TrackerField> priority = env.App->FindFieldSnapshotById(kPriorityField);
        BULK_REQUIRE(priority != nullptr);
        HeldBulkRequest held(ctx, env.Fake, TrackerBulkRowState::Applied);
        held.Release->store(true);
        NoMoreFailures cleanup;
        // The last round shows that the grid still saves after the three failures.
        for (const CommitStep step :
             {CommitStep::StartWorker, CommitStep::SendBatch, CommitStep::ApplyRow, CommitStep::None}) {
            PriorityPick pick = {};
            std::set<int> rows;
            BULK_REQUIRE(WaitForSettledGrid(ctx));
            BULK_REQUIRE(RowsToChange(*env.App, 2, &pick, &rows));
            SelectRows(rows);
            const std::set<std::string> ids = IdsAtRows(rows);
            const std::uint64_t jobId = g_ui.nextBulkJobId;
            env.Fake->BulkUpdateCalls.clear();
            FailCommitsAtForTest(step);
            BULK_REQUIRE(OpenBulkPopup(ctx, "Priority", 2, *rows.begin()));
            PickByTyping(ctx, pick.Typed);
            BULK_REQUIRE(FindJob(jobId) != nullptr);
            BULK_REQUIRE(WaitJobDone(ctx, jobId));
            BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));
            FailCommitsAtForTest(CommitStep::None);

            const bool sent = step == CommitStep::ApplyRow || step == CommitStep::None;
            const BulkSummary summary = smatchet::grid::bulk::Summarize(*FindJob(jobId));
            IM_CHECK_EQ_NO_RET(summary.Saved, sent ? 2 : 0);
            IM_CHECK_EQ_NO_RET(summary.Failed, sent ? 0 : 2);
            IM_CHECK_EQ_NO_RET(env.Fake->BulkUpdateCalls.size(), static_cast<std::size_t>(sent ? 1 : 0));
            IM_CHECK_NO_RET(g_ui.inFlightBatch == nullptr);
            IM_CHECK_EQ_NO_RET(CellsSaving(env, ids), 0);
            SelectRows({});
        }
    };
}

// BulkFieldEdit/Account_EditAndItsUndoNameTheKeyTheyWereMadeWith (#2922): a Linear edit takes the account when the user
// makes it, and its undo keeps that account after the key changed. No frame runs in between, so nothing is sent.
static void RegisterEditNamesItsAccount(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Account_EditAndItsUndoNameTheKeyTheyWereMadeWith");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));
        const std::shared_ptr<const TrackerField> priority = env.App->FindFieldSnapshotById(kPriorityField);
        BULK_REQUIRE(priority != nullptr);
        const TrackerConfig disk = ConfigManager::Load();
        TrackerConfig linear = disk;
        linear.LinearApiKey = "uitest-first-key";
        ConfigManager::Save(linear);
        const std::string key = "Linear:UITEST";
        const std::string first = smatchet::cache_keys::QueuedAccountMark(ConfigManager::Load(), key);

        PendingFieldEdit edit;
        edit.IssueId = "UITEST-1";
        edit.Field = *priority;
        edit.Values = {"High"};
        edit.OriginalValue = "Low";
        edit.HasOriginalValue = true;
        edit.Target = env.App->LatchPendingActionTarget();
        edit.Target.BackendKey = key;
        EnqueueGridFieldEdits(g_ui, std::vector<PendingFieldEdit>{edit}, false);
        PendingFieldEdit queued;
        if (!g_ui.queuedFieldEdits.empty()) {
            queued = g_ui.queuedFieldEdits.back();
        }
        g_ui.queuedFieldEdits.clear();

        linear.LinearApiKey = "uitest-second-key";
        ConfigManager::Save(linear);
        const std::string second = smatchet::cache_keys::QueuedAccountMark(ConfigManager::Load(), key);
        const auto context = g_ui.gridUndoContext.find(queued.UndoEntryId);
        const bool recorded = context != g_ui.gridUndoContext.end();
        const std::string ofUndo = recorded ? context->second.Target.QueuedAccount : std::string();
        g_ui.gridUndo = smatchet::grid::undo::History();
        g_ui.gridUndoContext.clear();
        ConfigManager::Save(disk);

        IM_CHECK_NO_RET(!first.empty() && first != second);
        IM_CHECK_STR_EQ_NO_RET(queued.Target.QueuedAccount.c_str(), first.c_str());
        IM_CHECK_NO_RET(recorded);
        IM_CHECK_STR_EQ_NO_RET(ofUndo.c_str(), first.c_str());
    };
}

// BulkFieldEdit/Held_ToastSaysTheEditWaitsForItsKeyOrServer (#2922, #3444): an edit that names another key or GitHub
// server than the settings is not sent although the tracker is reachable. The toast says why, for one cell and in the
// summary of a bulk job.
static void RegisterHeldEditToast(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Held_ToastSaysTheEditWaitsForItsKeyOrServer");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        const auto idle = [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); };
        BULK_REQUIRE(StepUntil(ctx, 600, idle));
        const std::shared_ptr<const TrackerField> priority = env.App->FindFieldSnapshotById(kPriorityField);
        BULK_REQUIRE(priority != nullptr);
        BULK_REQUIRE(Pane().ticketsSnapshot && !Pane().ticketsSnapshot->empty());
        SmatchetToastManager::Instance().ClearHistory();
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();

        PendingFieldEdit edit;
        edit.IssueId = Pane().ticketsSnapshot->front().id;
        edit.Field = *priority;
        edit.Values = {"1"};
        edit.Target = env.App->LatchPendingActionTargetForPane(Pane().id);
        // Never leak the row into a replay or a later test.
        const auto takeBack = [&] {
            std::vector<std::int64_t> rows;
            for (const PendingFieldEditRecord& rec : env.App->GetPendingFieldEdits()) {
                rows.push_back(rec.Id);
            }
            if (!rows.empty()) {
                env.App->DeletePendingFieldEdits(rows);
            }
            IM_CHECK_NO_RET(rows.size() == 1);
        };
        const auto sendAndTakeBack = [&] {
            EnqueueGridFieldEdits(g_ui, std::vector<PendingFieldEdit>{edit}, false);
            IM_CHECK_NO_RET(StepUntil(ctx, 600, idle));
            takeBack();
        };
        for (const bool site : {false, true}) {
            // An edit made with an earlier API key, then one made for a GitHub server the settings do not name.
            edit.Target.QueuedAccount = site ? "" : "uitest-earlier-key";
            edit.Target.BackendKey = site ? "GitHub@git.example.invalid/octo/one" : "Linear";
            edit.BulkJobId = 0;
            const std::string reason =
                site ? SmatchetLocalization::T("offline.waits_for_site",
                                               "Not sent: the settings name another site than this issue's. It waits "
                                               "in the offline queue until those settings are back.")
                     : SmatchetLocalization::T("toast.field_edit_waits_for_key",
                                               "Not sent: the account of the API key has changed or is not known yet. "
                                               "It waits in the offline queue.");
            SmatchetToastManager::Instance().ClearHistory();
            sendAndTakeBack();
            const ToastHistoryEntry* one =
                toast_ui_test::FindToastTitled(SmatchetLocalization::T("toast.queued_offline", "Queued Offline"));
            IM_CHECK_NO_RET(one != nullptr && one->Message == reason);

            // Annotate and the commands go through the app instead of the grid; it passes the reason on to them.
            const PendingActionSubmitResult direct =
                env.App->SubmitFieldEditOrQueue(edit.Target, edit.IssueId, *edit.Field, edit.Values);
            IM_CHECK_NO_RET(direct.K == PendingActionSubmitResult::Kind::Queued &&
                            (site ? direct.HeldForSite : direct.HeldForAccount));
            takeBack();

            smatchet::grid::bulk::BulkFieldEditJob job;
            job.Id = g_ui.nextBulkJobId++;
            job.PaneId = Pane().id;
            job.Field = *priority;
            smatchet::grid::bulk::BulkRow row;
            row.IssueId = edit.IssueId;
            job.Rows.push_back(row);
            g_ui.bulkFieldEditJobs[job.Id] = job;
            edit.BulkJobId = job.Id;
            sendAndTakeBack();
            const ToastHistoryEntry* bulk = toast_ui_test::FindToastTitled(BulkToastTitle("Priority"));
            IM_CHECK_NO_RET(bulk != nullptr && bulk->Message.find(reason) != std::string::npos);
        }
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore);
    };
}

// BulkFieldEdit/OpenDropdown_TicksSurvive*: the ticks of a cell's tick-box dropdown wait in the pane until it is gone.
// The real grid host, closing the pane and quitting each take them; none may be lost. The dropdown's state is planted,
// so no option list is needed.
namespace {

const char* const kTickedLabel = "uitest-ticked";

void PlantTicks(AppController& app, GridPane& pane, const std::string& issueId, int drawnFrame) {
    PendingFieldEdit edit;
    edit.IssueId = issueId;
    const std::shared_ptr<const TrackerField> labels = app.FindFieldSnapshotById(kLabelsField);
    if (labels) {
        edit.Field = *labels;
    }
    edit.Values = {kTickedLabel};
    edit.Target = app.LatchPendingActionTarget();
    std::vector<PendingFieldEdit> unused;
    smatchet::gridlist::OpenValues(pane.gridState, issueId + "::" + kLabelsField, {}, drawnFrame, unused);
    smatchet::gridlist::Collect(pane.gridState, std::move(edit));
}

bool TicksReachedTheQueue() {
    const auto isTicked = [](const PendingFieldEdit& e) { return e.Values == std::vector<std::string>{kTickedLabel}; };
    return (g_ui.hasInFlightEdit && isTicked(g_ui.inFlightEdit)) ||
           std::any_of(g_ui.queuedFieldEdits.begin(), g_ui.queuedFieldEdits.end(), isTicked);
}

} // namespace

static void RegisterOpenDropdownTicks(ImGuiTestEngine* engine) {
    ImGuiTest* gone = IM_REGISTER_TEST(engine, "BulkFieldEdit", "OpenDropdown_TicksSurviveTheCellGoing");
    gone->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        PlantTicks(*env.App, Pane(), IdAtRow(0), ImGui::GetFrameCount());
        BULK_REQUIRE(StepUntil(ctx, 60, [] { return TicksReachedTheQueue(); }));
        IM_CHECK_NO_RET(Pane().gridState.ListEdit.Key.empty());
        IM_CHECK_NO_RET(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));
    };

    ImGuiTest* quit = IM_REGISTER_TEST(engine, "BulkFieldEdit", "OpenDropdown_TicksSurviveQuitting");
    quit->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));
        const std::string issueId = IdAtRow(0);
        PlantTicks(*env.App, Pane(), issueId, ImGui::GetFrameCount());
        StashUnsentGridFieldEditsForShutdown(*env.App, g_ui); // no frame since: the dropdown is still open
        const UnsentFieldEdits handedOff = env.App->StashUnsentFieldEdits(UnsentFieldEdits());
        BULK_REQUIRE(handedOff.Waiting.size() == 1);
        IM_CHECK_STR_EQ_NO_RET(handedOff.Waiting[0].IssueId.c_str(), issueId.c_str());
        IM_CHECK_NO_RET(handedOff.Waiting[0].Values == std::vector<std::string>{kTickedLabel});
    };

    ImGuiTest* close = IM_REGISTER_TEST(engine, "BulkFieldEdit", "OpenDropdown_TicksSurviveClosingThePane");
    close->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        ctx->ItemClick("+##PaneAdd");
        BULK_REQUIRE(StepUntil(ctx, 300, [] { return g_ui.gridPanes.size() == 2; }));
        // Drawn "in the frame to come", as an open dropdown is: only the close itself may take the ticks.
        PlantTicks(*env.App, g_ui.gridPanes[1], IdAtRow(0), ImGui::GetFrameCount());
        g_ui.gridPanes[1].open = false;
        BULK_REQUIRE(StepUntil(ctx, 300, [] { return TicksReachedTheQueue(); }));
        IM_CHECK_NO_RET(StepUntil(ctx, 300, [] { return g_ui.gridPanes.size() == 1; }));
        IM_CHECK_NO_RET(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));
    };
}

// BulkFieldEdit/Suspend_*: Android may kill the app in the background without a clean exit, so the host saves on
// APP_CMD_SAVE_STATE (SaveUnsentGridFieldEditsBeforeSuspend). Every edit that waits is written to the offline queue
// and shown as queued; the app may also come back, so nothing may then be sent twice or be left behind.
namespace {

std::vector<PendingFieldEditRecord> QueuedRowsOf(AppController& app, const std::string& issueId, const char* fieldId) {
    std::vector<PendingFieldEditRecord> rows;
    for (const PendingFieldEditRecord& rec : app.GetPendingFieldEdits()) {
        if (rec.IssueKey == issueId && rec.FieldId == fieldId) {
            rows.push_back(rec);
        }
    }
    return rows;
}

// Takes the test's rows out of the offline queue, so no later case replays them.
void DropQueuedRows(AppController& app, const std::vector<std::string>& issueIds) {
    std::vector<std::int64_t> ids;
    for (const PendingFieldEditRecord& rec : app.GetPendingFieldEdits()) {
        if (std::find(issueIds.begin(), issueIds.end(), rec.IssueKey) != issueIds.end()) {
            ids.push_back(rec.Id);
        }
    }
    if (!ids.empty()) {
        (void)app.DeletePendingFieldEdits(ids);
    }
}

PendingFieldEdit WaitingPriorityEdit(AppController& app, const std::string& issueId, const char* value) {
    PendingFieldEdit edit;
    edit.IssueId = issueId;
    const std::shared_ptr<const TrackerField> priority = app.FindFieldSnapshotById(kPriorityField);
    if (priority) {
        edit.Field = *priority;
    }
    edit.Values = {value};
    edit.Target = app.LatchPendingActionTarget();
    return edit;
}

bool GridIsIdle() { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty() && !g_ui.suspendSave; }

// Stops the offline replay for the length of a case: the rows it wrote must still be there to be counted.
struct TrackerDownScope {
    ImGuiTestContext* Ctx;
    AppController& App;
    bool Down = false;
    TrackerDownScope(ImGuiTestContext* ctx, AppController& app) : Ctx(ctx), App(app) {
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        Down = WaitForConnectivity(Ctx, App, TrackerConnectivityState::TransportDown);
    }
    ~TrackerDownScope() {
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        (void)WaitForConnectivity(Ctx, App, TrackerConnectivityState::AuthenticatedReachable);
    }
};

// The rows of a cell that are on disk, the held ones too: what the next start finds after a kill.
std::vector<PendingFieldEditRecord> RowsOnDisk(AppController& app, const std::string& issueId, const char* fieldId) {
    std::vector<PendingFieldEditRecord> rows;
    const std::shared_ptr<ISyncCache> cache = app.SyncCacheShared();
    IM_CHECK_NO_RET(cache != nullptr);
    if (cache) {
        for (const PendingFieldEditRecord& rec : cache->LoadPendingFieldEdits()) {
            if (rec.IssueKey == issueId && rec.FieldId == fieldId) {
                rows.push_back(rec);
            }
        }
    }
    return rows;
}

// Stands in for a commit worker whose request is on its way, until the end of the case.
struct EditOnItsWay {
    EditOnItsWay(AppController& app, const std::vector<std::string>& ids) {
        std::vector<PendingFieldEdit> edits;
        for (const std::string& id : ids) {
            edits.push_back(WaitingPriorityEdit(app, id, "Trivial"));
        }
        g_ui.hasInFlightEdit = true;
        g_ui.inFlightEdit = edits.front();
        if (edits.size() > 1) {
            g_ui.inFlightBatch = std::make_shared<const std::vector<PendingFieldEdit>>(edits);
        }
        g_ui.inFlightCommitStarted = std::make_shared<std::atomic<bool>>(true);
        Rows = std::make_shared<smatchet::grid::commit::KeptEditRows>(edits.size());
        g_ui.inFlightKeptRows = Rows;
    }
    ~EditOnItsWay() { End(); }
    void End() {
        g_ui.hasInFlightEdit = false;
        g_ui.inFlightEdit = PendingFieldEdit();
        g_ui.inFlightBatch.reset();
        g_ui.inFlightCommitStarted.reset();
        g_ui.inFlightKeptRows.reset();
    }
    std::shared_ptr<smatchet::grid::commit::KeptEditRows> Rows;
};

FieldEditCommitResult ResultOf(FieldEditCommitResult::Kind kind) {
    FieldEditCommitResult result;
    result.CommitKind = kind;
    result.Ok = kind != FieldEditCommitResult::Kind::Failed;
    return result;
}

} // namespace

// BulkFieldEdit/Suspend_*: an edit whose request is on its way at the save. Android may kill the app before the answer,
// so a row keeps it; while the app lives that row is on disk only.
static void RegisterEditOnItsWayBeforeSuspend(ImGuiTestEngine* engine) {
    using smatchet::grid::commit::SettleCommitted;
    using Kind = FieldEditCommitResult::Kind;

    ImGuiTest* sent = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Suspend_EditBeingSentIsKeptUntilItsResult");
    sent->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        const std::string sending = IdAtRow(3);
        const std::string waitingId = IdAtRow(4);
        const std::size_t rowsBefore = env.App->GetPendingFieldEdits().size();
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        EditOnItsWay onItsWay(*env.App, {sending});
        g_ui.queuedFieldEdits.push_back(WaitingPriorityEdit(*env.App, waitingId, "Trivial"));
        // A newer edit of the cell being sent: that worker's result is applied later and must not land over it.
        g_ui.queuedFieldEdits.push_back(WaitingPriorityEdit(*env.App, sending, "Blocker"));

        for (int save = 0; save < 2; ++save) { // a second save before the answer writes nothing twice
            IM_CHECK_NO_RET(SaveUnsentGridFieldEditsBeforeSuspend(*env.App, g_ui, std::chrono::seconds(10)));
            IM_CHECK_NO_RET(g_ui.queuedFieldEdits.size() == 1 && g_ui.queuedFieldEdits.front().IssueId == sending);
            IM_CHECK_NO_RET(g_ui.hasInFlightEdit); // still its worker's to finish
            const std::vector<PendingFieldEditRecord> kept = RowsOnDisk(*env.App, sending, kPriorityField);
            BULK_REQUIRE(kept.size() == 2);
            IM_CHECK_NO_RET(kept[0].HasSentDisplayValue && !kept[0].SentDisplayValue.empty());
            IM_CHECK_NO_RET(!kept[1].HasSentDisplayValue);
            // What the first edit leaves is where the second starts, or the replay would ask about the user's own edit.
            IM_CHECK_NO_RET(kept[1].HasOriginalValue && kept[1].OriginalValue == kept[0].SentDisplayValue);
            IM_CHECK_NO_RET(kept[1].FieldsPayloadJson != kept[0].FieldsPayloadJson);
            IM_CHECK_NO_RET(QueuedRowsOf(*env.App, sending, kPriorityField).empty()); // not listed or sent
        }
        IM_CHECK_NO_RET(env.App->GetPendingFieldEdits().size() == rowsBefore + 1); // the other cell's
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore);
        DropQueuedRows(*env.App, {waitingId});

        SettleCommitted(*env.App, *onItsWay.Rows, 0, ResultOf(Kind::SavedOnline)); // the worker has its answer
        const std::vector<PendingFieldEditRecord> left = RowsOnDisk(*env.App, sending, kPriorityField);
        IM_CHECK_NO_RET(left.size() == 1 && !left[0].HasSentDisplayValue);

        // The app came back: the newer edit goes from memory, once, and its row is gone.
        onItsWay.End();
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        IM_CHECK_NO_RET(StepUntil(ctx, 600, [&] { return RowsOnDisk(*env.App, sending, kPriorityField).empty(); }));
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 1);
        IM_CHECK_NO_RET(!g_ui.waitingKeptRows);
    };

    ImGuiTest* early = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Suspend_ResultBeforeTheSaveWritesNoRow");
    early->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        const std::string id = IdAtRow(3);
        EditOnItsWay onItsWay(*env.App, {id}); // its result waits for a frame, and none runs in the background
        SettleCommitted(*env.App, *onItsWay.Rows, 0, ResultOf(Kind::SavedOnline));
        IM_CHECK_NO_RET(SaveUnsentGridFieldEditsBeforeSuspend(*env.App, g_ui, std::chrono::seconds(10)));
        IM_CHECK_NO_RET(RowsOnDisk(*env.App, id, kPriorityField).empty());
    };

    ImGuiTest* failed = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Suspend_FailedSendKeepsTheRowUntilShown");
    failed->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        const std::string id = IdAtRow(3);
        EditOnItsWay onItsWay(*env.App, {id});
        IM_CHECK_NO_RET(SaveUnsentGridFieldEditsBeforeSuspend(*env.App, g_ui, std::chrono::seconds(10)));
        const FieldEditCommitResult result = ResultOf(Kind::Failed);
        SettleCommitted(*env.App, *onItsWay.Rows, 0, result);
        IM_CHECK_NO_RET(RowsOnDisk(*env.App, id, kPriorityField).size() == 1); // nobody has seen the failure yet
        smatchet::grid::commit::SettleShownFailure(*env.App, onItsWay.Rows, 0, result);
        IM_CHECK_NO_RET(StepUntil(ctx, 600, [&] { return RowsOnDisk(*env.App, id, kPriorityField).empty(); }));
    };

    ImGuiTest* bulk = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Suspend_BulkBatchKeepsOneRowPerIssue");
    bulk->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        const std::vector<std::string> ids = {IdAtRow(3), IdAtRow(4), IdAtRow(5)};
        EditOnItsWay onItsWay(*env.App, ids);
        IM_CHECK_NO_RET(SaveUnsentGridFieldEditsBeforeSuspend(*env.App, g_ui, std::chrono::seconds(10)));
        for (const std::string& id : ids) {
            IM_CHECK_NO_RET(RowsOnDisk(*env.App, id, kPriorityField).size() == 1);
        }
        SettleCommitted(*env.App, *onItsWay.Rows, 1, ResultOf(Kind::SavedOnline));
        IM_CHECK_NO_RET(RowsOnDisk(*env.App, ids[0], kPriorityField).size() == 1);
        IM_CHECK_NO_RET(RowsOnDisk(*env.App, ids[1], kPriorityField).empty());
        SettleCommitted(*env.App, *onItsWay.Rows, 0, ResultOf(Kind::SavedOnline));
        SettleCommitted(*env.App, *onItsWay.Rows, 2, ResultOf(Kind::QueuedOffline));
        IM_CHECK_NO_RET(RowsOnDisk(*env.App, ids[2], kPriorityField).empty());
    };

    // The edit on its way finished in the background, so the next save writes the newer edit as an ordinary row. The
    // first save's copy goes only after that.
    ImGuiTest* again = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Suspend_EarlierCopyStaysUntilTheNewRowIsWritten");
    again->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        const std::string id = IdAtRow(3);
        for (const bool refused : {true, false}) {
            EditOnItsWay onItsWay(*env.App, {id});
            g_ui.queuedFieldEdits.push_back(WaitingPriorityEdit(*env.App, id, "Blocker"));
            IM_CHECK_NO_RET(SaveUnsentGridFieldEditsBeforeSuspend(*env.App, g_ui, std::chrono::seconds(10)));
            SettleCommitted(*env.App, *onItsWay.Rows, 0, ResultOf(Kind::SavedOnline));
            onItsWay.End();
            const std::vector<PendingFieldEditRecord> copy = RowsOnDisk(*env.App, id, kPriorityField);
            BULK_REQUIRE(copy.size() == 1 && g_ui.queuedFieldEdits.size() == 1);
            if (refused) {
                TrackerField structured = FieldWithId("customfield_uitest_structured");
                structured.Family = TrackerFieldFamily::StructuredSingle; // a kind the offline queue cannot hold
                g_ui.queuedFieldEdits.front().Field = structured;
            }
            const bool saved = SaveUnsentGridFieldEditsBeforeSuspend(*env.App, g_ui, std::chrono::seconds(10));
            IM_CHECK_NO_RET(saved != refused);
            const std::vector<PendingFieldEditRecord> left = RowsOnDisk(*env.App, id, kPriorityField);
            IM_CHECK_NO_RET(left.size() == 1 && (left[0].Id == copy[0].Id) == refused);
            g_ui.queuedFieldEdits.clear();
            DropQueuedRows(*env.App, {id});
            IM_CHECK_NO_RET(StepUntil(ctx, 600, [&] { return RowsOnDisk(*env.App, id, kPriorityField).empty(); }));
        }
    };

    // A quit queues the edits itself, so the rows of the save before it must go then.
    ImGuiTest* quit = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Suspend_QuitAfterwardsLeavesNoSecondCopy");
    quit->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        const std::string id = IdAtRow(3);
        EditOnItsWay onItsWay(*env.App, {id});
        g_ui.queuedFieldEdits.push_back(WaitingPriorityEdit(*env.App, id, "Blocker"));
        IM_CHECK_NO_RET(SaveUnsentGridFieldEditsBeforeSuspend(*env.App, g_ui, std::chrono::seconds(10)));
        IM_CHECK_NO_RET(RowsOnDisk(*env.App, id, kPriorityField).size() == 2);

        StashUnsentGridFieldEditsForShutdown(*env.App, g_ui);
        const UnsentFieldEdits handedOff = env.App->StashUnsentFieldEdits(UnsentFieldEdits());
        IM_CHECK_NO_RET(handedOff.Waiting.size() == 1);
        BULK_REQUIRE(handedOff.DropKeptRows != nullptr);
        handedOff.DropKeptRows();
        const std::vector<PendingFieldEditRecord> left = RowsOnDisk(*env.App, id, kPriorityField);
        IM_CHECK_NO_RET(left.size() == 1 && left[0].HasSentDisplayValue); // its worker ran and settles it
        SettleCommitted(*env.App, *onItsWay.Rows, 0, ResultOf(Kind::SavedOnline));
        IM_CHECK_NO_RET(RowsOnDisk(*env.App, id, kPriorityField).empty());
    };
}

// The same with the real commit workers, held in the tracker's answer: they are what has to remove the rows.
static void RegisterRealWorkerBeforeSuspend(ImGuiTestEngine* engine) {
    ImGuiTest* single = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Suspend_CommitWorkerRemovesItsRow");
    single->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        const std::string id = IdAtRow(3);
        for (const bool refused : {false, true}) { // a refused edit's row goes once the user is shown the failure
            const int waitingBefore = env.App->ReplayOfflineQueuesNow(true).FieldEdits;
            const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
            std::promise<void> release;
            env.Fake->HoldUpdateIssueFields(release.get_future().share());
            if (refused) {
                env.Fake->EnqueueUpdateIssueFieldsFailure("refused");
            }
            g_ui.queuedFieldEdits.push_back(WaitingPriorityEdit(*env.App, id, refused ? "Blocker" : "Trivial"));
            IM_CHECK_NO_RET(
                StepUntil(ctx, 600, [&] { return env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 1; }));
            IM_CHECK_NO_RET(SaveUnsentGridFieldEditsBeforeSuspend(*env.App, g_ui, std::chrono::seconds(10)));
            IM_CHECK_NO_RET(RowsOnDisk(*env.App, id, kPriorityField).size() == 1);
            IM_CHECK_NO_RET(env.App->ReplayOfflineQueuesNow(true).FieldEdits == waitingBefore); // on its way already
            env.Fake->HoldUpdateIssueFields(std::shared_future<void>());
            release.set_value();
            BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
            IM_CHECK_NO_RET(StepUntil(ctx, 600, [&] { return RowsOnDisk(*env.App, id, kPriorityField).empty(); }));
            IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 1);
        }
    };

    ImGuiTest* bulk = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Suspend_BulkWorkerRemovesItsRows");
    bulk->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        const std::shared_ptr<const TrackerField> priority = env.App->FindFieldSnapshotById(kPriorityField);
        BULK_REQUIRE(priority != nullptr);
        for (const TrackerBulkRowState answer : {TrackerBulkRowState::Applied, TrackerBulkRowState::Unknown}) {
            PriorityPick pick = {};
            std::set<int> rows;
            BULK_REQUIRE(RowsToChange(*env.App, 3, &pick, &rows));
            const std::set<std::string> idSet = IdsAtRows(rows);
            const std::vector<std::string> ids(idSet.begin(), idSet.end());
            HeldBulkRequest held(ctx, env.Fake, answer);
            IM_CHECK_NO_RET(StartBulkFieldEdit(*env.App, g_ui, Pane().id, *priority, ids, {pick.Name},
                                               smatchet::grid::bulk::BulkMode::Replace, false) != 0);
            BULK_REQUIRE(StepUntil(ctx, 600, [&held] { return held.Entered->load(); }));
            IM_CHECK_NO_RET(SaveUnsentGridFieldEditsBeforeSuspend(*env.App, g_ui, std::chrono::seconds(10)));
            for (const std::string& id : ids) {
                IM_CHECK_NO_RET(RowsOnDisk(*env.App, id, kPriorityField).size() == 1);
            }
            held.Release->store(true);
            BULK_REQUIRE(StepUntil(ctx, 900, [] { return GridIsIdle(); }));
            for (const std::string& id : ids) {
                IM_CHECK_NO_RET(StepUntil(ctx, 600, [&] { return RowsOnDisk(*env.App, id, kPriorityField).empty(); }));
            }
        }
    };

    // The request timed out in the background and its worker queued the edit; a newer edit of the cell waits behind it.
    ImGuiTest* queued = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Suspend_EditThatEndsInTheQueueStaysFirst");
    queued->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        const TrackerDownScope down(ctx, *env.App);
        BULK_REQUIRE(down.Down);
        const std::string id = IdAtRow(3);
        EditOnItsWay onItsWay(*env.App, {id});
        g_ui.queuedFieldEdits.push_back(WaitingPriorityEdit(*env.App, id, "Blocker"));
        IM_CHECK_NO_RET(SaveUnsentGridFieldEditsBeforeSuspend(*env.App, g_ui, std::chrono::seconds(10)));
        const std::vector<PendingFieldEditRecord> kept = RowsOnDisk(*env.App, id, kPriorityField);
        BULK_REQUIRE(kept.size() == 2);

        FieldEditCommitRequest request;
        request.IssueId = id;
        request.Field = *g_ui.inFlightEdit.Field;
        request.Values = g_ui.inFlightEdit.Values;
        request.Target = g_ui.inFlightEdit.Target;
        const FieldEditCommitResult result =
            smatchet::grid::commit::ToCommitResult(env.App->QueueFieldEditRequestWithoutSending(request));
        BULK_REQUIRE(result.QueueId != 0);
        smatchet::grid::commit::SettleCommitted(*env.App, *onItsWay.Rows, 0, result);

        const std::vector<PendingFieldEditRecord> left = RowsOnDisk(*env.App, id, kPriorityField);
        BULK_REQUIRE(left.size() == 2);
        IM_CHECK_NO_RET(left[0].Id == kept[0].Id && left[0].HasSentDisplayValue);
        IM_CHECK_NO_RET(left[1].Id == kept[1].Id);
        const std::vector<PendingFieldEditRecord> shown = QueuedRowsOf(*env.App, id, kPriorityField);
        IM_CHECK_NO_RET(shown.size() == 1 && shown[0].Id == kept[0].Id);
        g_ui.queuedFieldEdits.clear();
        onItsWay.End();
        IM_CHECK_NO_RET(StepUntil(ctx, 600, [&] { return RowsOnDisk(*env.App, id, kPriorityField).size() == 1; }));
        DropQueuedRows(*env.App, {id});
    };
}

static void RegisterSaveBeforeSuspend(ImGuiTestEngine* engine) {
    ImGuiTest* waiting = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Suspend_WaitingEditsReachTheOfflineQueue");
    waiting->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        TrackerDownScope down(ctx, *env.App);
        BULK_REQUIRE(down.Down);
        const std::vector<std::string> ids = {IdAtRow(0), IdAtRow(1), IdAtRow(2)};
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        // Filled without yielding a frame, so the pump sends none of them: the state a press on Home finds.
        for (const std::string& id : ids) {
            g_ui.queuedFieldEdits.push_back(WaitingPriorityEdit(*env.App, id, "Trivial"));
        }
        PlantTicks(*env.App, Pane(), ids[0], ImGui::GetFrameCount()); // a dropdown still open holds its ticks

        const bool finished = SaveUnsentGridFieldEditsBeforeSuspend(*env.App, g_ui, std::chrono::seconds(10));

        IM_CHECK_NO_RET(finished);
        IM_CHECK_NO_RET(g_ui.queuedFieldEdits.empty()); // an edit written to the queue leaves the grid's own
        IM_CHECK_NO_RET(!g_ui.suspendSave);
        IM_CHECK_NO_RET(Pane().gridState.ListEdit.Key.empty());
        for (const std::string& id : ids) {
            IM_CHECK_NO_RET(QueuedRowsOf(*env.App, id, kPriorityField).size() == 1);
            // Shown at once, and saved with the row, so the reopened app shows it too.
            IM_CHECK_NO_RET(PriorityIs(*env.App, id, "Trivial", "5"));
        }
        IM_CHECK_NO_RET(QueuedRowsOf(*env.App, ids[0], kLabelsField).size() == 1);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore);   // written, not sent
        IM_CHECK_NO_RET(toast_ui_test::FindToastTitled("Edits kept") != nullptr); // one toast for the save

        // The app came back instead of being killed: no frame sends these edits a second time.
        ctx->Yield(30);
        IM_CHECK_NO_RET(g_ui.queuedFieldEdits.empty() && !g_ui.hasInFlightEdit);
        IM_CHECK_NO_RET(QueuedRowsOf(*env.App, ids[1], kPriorityField).size() == 1);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore);
        DropQueuedRows(*env.App, ids);
    };

    ImGuiTest* refused = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Suspend_EditTheQueueRefusesStaysToBeSent");
    refused->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        const std::string refusedId = IdAtRow(5);
        const std::string takenId = IdAtRow(6);
        const std::size_t rowsBefore = env.App->GetPendingFieldEdits().size();
        PendingFieldEdit notQueueable = WaitingPriorityEdit(*env.App, refusedId, "Trivial");
        TrackerField structured = FieldWithId("customfield_uitest_structured");
        structured.Family = TrackerFieldFamily::StructuredSingle; // a kind the offline queue cannot hold
        notQueueable.Field = structured;
        g_ui.queuedFieldEdits.push_back(notQueueable);
        g_ui.queuedFieldEdits.push_back(WaitingPriorityEdit(*env.App, takenId, "Trivial"));

        const bool finished = SaveUnsentGridFieldEditsBeforeSuspend(*env.App, g_ui, std::chrono::seconds(10));

        IM_CHECK_NO_RET(!finished);                      // the refused edit is still only in memory
        BULK_REQUIRE(g_ui.queuedFieldEdits.size() == 1); // back where a resumed app sends it from
        IM_CHECK_STR_EQ_NO_RET(g_ui.queuedFieldEdits.front().IssueId.c_str(), refusedId.c_str());
        IM_CHECK_NO_RET(env.App->GetPendingFieldEdits().size() == rowsBefore + 1);
        IM_CHECK_NO_RET(QueuedRowsOf(*env.App, takenId, kPriorityField).size() == 1);
        g_ui.queuedFieldEdits.clear();
        DropQueuedRows(*env.App, {takenId});
    };

    ImGuiTest* noWorker = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Suspend_NoWorkerKeepsTheEditsInOrder");
    noWorker->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        const std::size_t rowsBefore = env.App->GetPendingFieldEdits().size();
        g_ui.queuedFieldEdits.push_back(WaitingPriorityEdit(*env.App, IdAtRow(7), "Trivial"));
        g_ui.queuedFieldEdits.push_back(WaitingPriorityEdit(*env.App, IdAtRow(8), "Trivial"));

        smatchet::grid::commit::FailCommitsAtForTest(smatchet::grid::commit::CommitStep::StartWorker);
        const bool finished = SaveUnsentGridFieldEditsBeforeSuspend(*env.App, g_ui, std::chrono::seconds(10));
        smatchet::grid::commit::FailCommitsAtForTest(smatchet::grid::commit::CommitStep::None);

        IM_CHECK_NO_RET(!finished); // nothing was written
        IM_CHECK_NO_RET(!g_ui.suspendSave);
        BULK_REQUIRE(g_ui.queuedFieldEdits.size() == 2);
        IM_CHECK_STR_EQ_NO_RET(g_ui.queuedFieldEdits[0].IssueId.c_str(), IdAtRow(7).c_str());
        IM_CHECK_STR_EQ_NO_RET(g_ui.queuedFieldEdits[1].IssueId.c_str(), IdAtRow(8).c_str());
        IM_CHECK_NO_RET(env.App->GetPendingFieldEdits().size() == rowsBefore);
        g_ui.queuedFieldEdits.clear();
    };

    // The worker was made but the quit came before it ran (AppController skips such a task): the quit's own hand-off
    // takes the rows, once.
    ImGuiTest* quit = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Suspend_QuitBeforeTheSaveRanHandsTheRowsOff");
    quit->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        const std::size_t rowsBefore = env.App->GetPendingFieldEdits().size();
        g_ui.queuedFieldEdits.push_back(WaitingPriorityEdit(*env.App, IdAtRow(9), "Trivial"));
        g_ui.queuedFieldEdits.push_back(WaitingPriorityEdit(*env.App, IdAtRow(10), "Trivial"));

        smatchet::grid::commit::FailCommitsAtForTest(smatchet::grid::commit::CommitStep::RunSuspendSave);
        const bool finished = SaveUnsentGridFieldEditsBeforeSuspend(*env.App, g_ui, std::chrono::milliseconds(200));
        IM_CHECK_NO_RET(!finished);
        IM_CHECK_NO_RET(g_ui.suspendSave != nullptr); // the rows are held for the worker
        // An edit made after the app came back waits behind them: no frame sends it while the save is unfinished.
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        g_ui.queuedFieldEdits.push_back(WaitingPriorityEdit(*env.App, IdAtRow(11), "Trivial"));
        ctx->Yield(5);
        IM_CHECK_NO_RET(g_ui.queuedFieldEdits.size() == 1 && !g_ui.hasInFlightEdit);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore);
        smatchet::grid::commit::FailCommitsAtForTest(smatchet::grid::commit::CommitStep::None);

        StashUnsentGridFieldEditsForShutdown(*env.App, g_ui);
        const UnsentFieldEdits handedOff = env.App->StashUnsentFieldEdits(UnsentFieldEdits());
        IM_CHECK_NO_RET(!g_ui.suspendSave);
        BULK_REQUIRE(handedOff.Waiting.size() == 3);
        IM_CHECK_STR_EQ_NO_RET(handedOff.Waiting[0].IssueId.c_str(), IdAtRow(9).c_str());
        IM_CHECK_STR_EQ_NO_RET(handedOff.Waiting[1].IssueId.c_str(), IdAtRow(10).c_str());
        IM_CHECK_STR_EQ_NO_RET(handedOff.Waiting[2].IssueId.c_str(), IdAtRow(11).c_str()); // the newer one last
        IM_CHECK_NO_RET(env.App->GetPendingFieldEdits().size() == rowsBefore);
    };

    // The wait ran out before the worker was done and the app came back: the results are applied by a later frame,
    // once, and an edit made meanwhile is sent only after that.
    ImGuiTest* late = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Suspend_SaveThatOutlivesItsWaitIsAppliedOnce");
    late->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        TrackerDownScope down(ctx, *env.App);
        BULK_REQUIRE(down.Down);
        const std::vector<std::string> ids = {IdAtRow(7), IdAtRow(8)};
        const std::string laterId = IdAtRow(9);
        for (const std::string& id : ids) {
            g_ui.queuedFieldEdits.push_back(WaitingPriorityEdit(*env.App, id, "Trivial"));
        }

        const bool finished = SaveUnsentGridFieldEditsBeforeSuspend(*env.App, g_ui, std::chrono::milliseconds(0));

        // No wait at all: the worker is normally still writing. If it won the race, the rows are there already.
        IM_CHECK_NO_RET(g_ui.suspendSave != nullptr ||
                        (finished && QueuedRowsOf(*env.App, ids[1], kPriorityField).size() == 1));
        g_ui.queuedFieldEdits.push_back(WaitingPriorityEdit(*env.App, laterId, "Trivial"));
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.suspendSave; }));
        for (const std::string& id : ids) {
            IM_CHECK_NO_RET(QueuedRowsOf(*env.App, id, kPriorityField).size() == 1);
            IM_CHECK_NO_RET(PriorityIs(*env.App, id, "Trivial", "5"));
        }
        IM_CHECK_NO_RET(toast_ui_test::FindToastTitled("Edits kept") != nullptr);
        // The later edit goes the ordinary way (the tracker is down, so it is queued), and nothing is applied twice.
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        ctx->Yield(30);
        for (const std::string& id : ids) {
            IM_CHECK_NO_RET(QueuedRowsOf(*env.App, id, kPriorityField).size() == 1);
        }
        IM_CHECK_NO_RET(QueuedRowsOf(*env.App, laterId, kPriorityField).size() == 1);
        DropQueuedRows(*env.App, {ids[0], ids[1], laterId});
    };

    // A second suspend while the first save's worker still holds its rows starts no second worker: a newer edit of
    // one of those cells would otherwise be written first.
    ImGuiTest* second = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Suspend_SecondSaveWaitsForTheFirst");
    second->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        const std::size_t rowsBefore = env.App->GetPendingFieldEdits().size();
        const std::string id = IdAtRow(9);
        g_ui.queuedFieldEdits.push_back(WaitingPriorityEdit(*env.App, id, "Trivial"));
        smatchet::grid::commit::FailCommitsAtForTest(smatchet::grid::commit::CommitStep::RunSuspendSave);
        IM_CHECK_NO_RET(!SaveUnsentGridFieldEditsBeforeSuspend(*env.App, g_ui, std::chrono::milliseconds(100)));
        const std::shared_ptr<smatchet::grid::commit::SuspendSave> first = g_ui.suspendSave;
        BULK_REQUIRE(first != nullptr);

        g_ui.queuedFieldEdits.push_back(WaitingPriorityEdit(*env.App, id, "Trivial")); // the same cell, newer
        const bool finished = SaveUnsentGridFieldEditsBeforeSuspend(*env.App, g_ui, std::chrono::milliseconds(100));

        IM_CHECK_NO_RET(!finished);
        IM_CHECK_NO_RET(g_ui.suspendSave == first);
        IM_CHECK_NO_RET(g_ui.queuedFieldEdits.size() == 1);
        IM_CHECK_NO_RET(env.App->GetPendingFieldEdits().size() == rowsBefore);
        smatchet::grid::commit::FailCommitsAtForTest(smatchet::grid::commit::CommitStep::None);
        StashUnsentGridFieldEditsForShutdown(*env.App, g_ui);
        const UnsentFieldEdits handedOff = env.App->StashUnsentFieldEdits(UnsentFieldEdits());
        IM_CHECK_NO_RET(handedOff.Waiting.size() == 2); // the held one first, then the newer
    };

    // The quit came after the worker took the rows: the worker writes them, and the quit's hand-off does not take
    // them a second time.
    ImGuiTest* claimed = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Suspend_QuitAfterTheWorkerTookTheRowsQueuesOnce");
    claimed->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        TrackerDownScope down(ctx, *env.App);
        BULK_REQUIRE(down.Down);
        const std::string id = IdAtRow(10);
        g_ui.queuedFieldEdits.push_back(WaitingPriorityEdit(*env.App, id, "Trivial"));
        SaveUnsentGridFieldEditsBeforeSuspend(*env.App, g_ui, std::chrono::milliseconds(0));
        // No frame is yielded, so the worker's results are not applied yet: only its queue row shows it ran.
        for (int i = 0; i < 500 && QueuedRowsOf(*env.App, id, kPriorityField).empty(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        BULK_REQUIRE(QueuedRowsOf(*env.App, id, kPriorityField).size() == 1);

        StashUnsentGridFieldEditsForShutdown(*env.App, g_ui);
        const UnsentFieldEdits handedOff = env.App->StashUnsentFieldEdits(UnsentFieldEdits());

        IM_CHECK_NO_RET(handedOff.Waiting.empty());
        IM_CHECK_NO_RET(!g_ui.suspendSave);
        ctx->Yield(30); // the worker's completion still arrives; it changes nothing
        IM_CHECK_NO_RET(QueuedRowsOf(*env.App, id, kPriorityField).size() == 1);
        IM_CHECK_NO_RET(g_ui.queuedFieldEdits.empty() && !g_ui.hasInFlightEdit);
        DropQueuedRows(*env.App, {id});
    };

    // SmatchetUI::SaveBeforeSuspend, the method the host calls, also writes a view layout change still waiting for
    // its timer.
    ImGuiTest* member = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Suspend_HostMethodFlushesTheWaitingViewLayout");
    member->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        g_ui.viewLayoutSaveAt = std::chrono::steady_clock::now() + std::chrono::hours(1); // a change, timer running
        SmatchetUiTestRequestSaveBeforeSuspend();
        BULK_REQUIRE(StepUntil(ctx, 120, [] { return SmatchetUiTestSaveBeforeSuspendResult() >= 0; }));
        const bool disarmed = g_ui.viewLayoutSaveAt == std::chrono::steady_clock::time_point::max();
        g_ui.viewLayoutSaveAt = std::chrono::steady_clock::time_point::max();
        IM_CHECK_NO_RET(SmatchetUiTestSaveBeforeSuspendResult() == 1); // nothing was waiting
        IM_CHECK_NO_RET(disarmed);
    };

    // The host's entry: the mobile shell's own layout file is written, completions posted since the last frame run
    // first, then the edits are saved.
    ImGuiTest* whole = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Suspend_HostEntryWritesTheMobileLayoutAndTheEdits");
    whole->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return GridIsIdle(); }));
        TrackerDownScope down(ctx, *env.App);
        BULK_REQUIRE(down.Down);
        const std::string id = IdAtRow(10);
        const std::string mobileIni = ConfigManager::GetMobileImGuiSettingsPath();
        // This run's profile may hold a mobile layout another test reads: it is set aside and put back.
        const std::string keptIni = mobileIni + ".kept-by-test";
        std::error_code ec;
        const bool hadFile = ghc::filesystem::exists(mobileIni, ec);
        if (hadFile) {
            ghc::filesystem::rename(mobileIni, keptIni, ec);
            BULK_REQUIRE(!ec);
        }
        bool postedRan = false;
        env.App->mainThreadDispatcher.PostCompletionToMainThread([&postedRan]() { postedRan = true; });
        g_ui.queuedFieldEdits.push_back(WaitingPriorityEdit(*env.App, id, "Trivial"));
        const bool seeded = g_ui.mobileDockSeeded;
        g_ui.mobileDockSeeded = true; // only for the call: no frame is drawn with it

        const bool finished = SaveLayoutAndUnsentEditsBeforeSuspend(*env.App, g_ui, std::chrono::seconds(10));

        g_ui.mobileDockSeeded = seeded;
        IM_CHECK_NO_RET(finished);
        IM_CHECK_NO_RET(postedRan);
        IM_CHECK_NO_RET(ghc::filesystem::exists(mobileIni, ec) && ghc::filesystem::file_size(mobileIni, ec) > 0);
        IM_CHECK_NO_RET(g_ui.queuedFieldEdits.empty() && !g_ui.suspendSave);
        IM_CHECK_NO_RET(QueuedRowsOf(*env.App, id, kPriorityField).size() == 1);
        ghc::filesystem::remove(mobileIni, ec);
        if (hadFile) {
            ghc::filesystem::rename(keptIni, mobileIni, ec);
        }
        DropQueuedRows(*env.App, {id});
    };
}

// BulkFieldEdit/Command_DryRunThenSetOnAWorkerThread: ticket.set_field_bulk from a non-UI thread (the CLI / MCP shape)
// plans from the cache on --dry-run without touching the tracker, then writes every ticket and reports per row.
static void RegisterCommandPath(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Command_DryRunThenSetOnAWorkerThread");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        const std::shared_ptr<const TrackerField> priority = env.App->FindFieldSnapshotById(kPriorityField);
        BULK_REQUIRE(priority != nullptr);
        std::string trivialId;
        for (const TrackerFieldOption& option : priority->AllowedValueOptions) {
            if (option.Value == "Trivial") {
                trivialId = option.Id;
            }
        }
        BULK_REQUIRE(!trivialId.empty());
        nlohmann::json ids = nlohmann::json::array();
        for (const std::string& id : IdsAtRows(FirstRows(3))) {
            ids.push_back(id);
        }
        const nlohmann::json args = {{"ids", ids}, {"field", kPriorityField}, {"value", trivialId}};
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();

        const smatchet::cmd::CommandResult dry = RunCommand(ctx, env.App, "ticket.set_field_bulk", args, true);
        BULK_REQUIRE(dry.Ok && dry.Data != nullptr);
        const nlohmann::json& planned = (*dry.Data)["wouldDo"]["rows"];
        IM_CHECK_NO_RET(planned.is_array() && planned.size() == 3);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore); // a dry run sends nothing

        // A ticket that already holds the value is planned as skipped, not written again: "High" is on the odd keys.
        {
            const smatchet::cmd::CommandResult same = RunCommand(
                ctx, env.App, "ticket.set_field_bulk", {{"ids", ids}, {"field", kPriorityField}, {"value", "2"}}, true);
            BULK_REQUIRE(same.Ok && same.Data != nullptr);
            for (const nlohmann::json& entry : (*same.Data)["wouldDo"]["rows"]) {
                const std::string id = entry["id"].get<std::string>();
                const bool wasHigh = std::stoi(id.substr(id.find('-') + 1)) % 2 == 1;
                IM_CHECK_NO_RET(entry.contains("skip") == wasHigh);
            }
        }

        const smatchet::cmd::CommandResult run = RunCommand(ctx, env.App, "ticket.set_field_bulk", args);
        BULK_REQUIRE(run.Ok && run.Data != nullptr);
        IM_CHECK_NO_RET((*run.Data)["saved"].get<int>() + (*run.Data)["queued"].get<int>() == 3);
        IM_CHECK_NO_RET((*run.Data)["failed"].get<int>() == 0);
        IM_CHECK_NO_RET((*run.Data)["rows"].size() == 3);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 3);

        // Bad input is refused before anything is sent.
        const smatchet::cmd::CommandResult bad =
            RunCommand(ctx, env.App, "ticket.set_field_bulk",
                       {{"ids", nlohmann::json::array()}, {"field", kPriorityField}, {"value", "1"}});
        IM_CHECK_NO_RET(!bad.Ok);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 3);
    };
}

// BulkFieldEdit/Labels_SecondAddKeepsTheFirst (#2997): a label added to rows whose earlier label change still waits is
// added to that change. The row whose earlier change is being sent is skipped: its result is not known yet.
// The waiting edits of one job share one copy of the field (#2999).
static void RegisterLabelsSecondAdd(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Labels_SecondAddKeepsTheFirst");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));
        const std::shared_ptr<const TrackerField> labels = env.App->FindFieldSnapshotById(kLabelsField);
        BULK_REQUIRE(labels != nullptr);
        const std::set<std::string> idSet = IdsAtRows(EditableRows(4));
        const std::vector<std::string> ids(idSet.begin(), idSet.end());
        std::map<std::string, std::set<std::string>> before;
        for (const std::string& id : ids) {
            before[id] = LabelsOf(*env.App, id);
        }

        std::promise<void> release;
        env.Fake->HoldUpdateIssueFields(release.get_future().share());
        const std::uint64_t first = StartBulkFieldEdit(*env.App, g_ui, Pane().id, *labels, ids, {"wave-one"},
                                                       smatchet::grid::bulk::BulkMode::Add, false);
        IM_CHECK_NO_RET(first != 0);
        IM_CHECK_NO_RET(g_ui.queuedFieldEdits.size() == ids.size());
        for (const PendingFieldEdit& edit : g_ui.queuedFieldEdits) {
            IM_CHECK_NO_RET(&*edit.Field == &*g_ui.queuedFieldEdits.front().Field);
        }
        IM_CHECK_NO_RET(StepUntil(ctx, 120, [] { return g_ui.hasInFlightEdit; }));
        const std::string sending = g_ui.inFlightEdit.IssueId;
        const std::uint64_t second = StartBulkFieldEdit(*env.App, g_ui, Pane().id, *labels, ids, {"wave-two"},
                                                        smatchet::grid::bulk::BulkMode::Add, false);
        IM_CHECK_NO_RET(second != 0);
        env.Fake->HoldUpdateIssueFields(std::shared_future<void>());
        release.set_value();
        BULK_REQUIRE(second != 0 && FindJob(second) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, second));
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));

        for (const std::string& id : ids) {
            std::set<std::string> want = before[id];
            want.insert("wave-one");
            if (id != sending) {
                want.insert("wave-two");
            }
            IM_CHECK_NO_RET(LabelsOf(*env.App, id) == want);
        }
        const BulkSummary summary = smatchet::grid::bulk::Summarize(*FindJob(second));
        IM_CHECK_NO_RET(summary.Saved == 3);
        IM_CHECK_NO_RET(summary.Skipped == 1);
    };
}

// #2997 where the tracker takes many rows in one request: a row whose labels are still being sent in such a batch is
// skipped like the row of a single save, and one whose result is applied already takes the new label.
static void RegisterLabelsAddDuringBatch(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "BulkRequest_LabelsAddSkipsRowsStillInABatch");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));
        const std::shared_ptr<const TrackerField> labels = env.App->FindFieldSnapshotById(kLabelsField);
        BULK_REQUIRE(labels != nullptr);
        const std::set<std::string> idSet = IdsAtRows(EditableRows(2));
        const std::vector<std::string> ids(idSet.begin(), idSet.end());
        std::vector<PendingFieldEdit> batch(ids.size());
        for (std::size_t i = 0; i < ids.size(); ++i) {
            batch[i].IssueId = ids[i];
            batch[i].Field = *labels;
            batch[i].Target = env.App->LatchPendingActionTarget();
        }
        g_ui.inFlightBatchApplied = {1, 0};
        g_ui.inFlightBatch = std::make_shared<const std::vector<PendingFieldEdit>>(std::move(batch));
        g_ui.inFlightEdit = PendingFieldEdit();
        g_ui.hasInFlightEdit = true;
        const std::uint64_t job = StartBulkFieldEdit(*env.App, g_ui, Pane().id, *labels, ids, {"during-batch"},
                                                     smatchet::grid::bulk::BulkMode::Add, false);
        g_ui.hasInFlightEdit = false;
        g_ui.inFlightBatch.reset();
        g_ui.inFlightBatchApplied.clear();
        BULK_REQUIRE(job != 0 && FindJob(job) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, job));
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));
        IM_CHECK_NO_RET(LabelsOf(*env.App, ids[0]).count("during-batch") == 1);
        IM_CHECK_NO_RET(LabelsOf(*env.App, ids[1]).count("during-batch") == 0);
        IM_CHECK_NO_RET(smatchet::grid::bulk::Summarize(*FindJob(job)).Skipped == 1);
    };
}

// Records a "Low" to "High" change of `issueId` in the pane's history, not settled yet. Returns its entry id.
static std::uint64_t PushUndoEntryForTest(const PendingActionTarget& target, const TrackerField& field,
                                          const std::string& issueId, smatchet::grid::undo::Stack stack) {
    smatchet::grid::undo::CellChange change;
    change.IssueId = issueId;
    change.FieldId = field.Id;
    change.Before = {"4"};
    change.After = {"2"};
    change.BeforeDisplay = "Low";
    change.AfterDisplay = "High";
    smatchet::grid::undo::Entry entry;
    entry.PaneId = Pane().id;
    entry.Changes.push_back(change);
    const std::uint64_t id = g_ui.gridUndo.Push(std::move(entry), stack);
    GridUndoContext context;
    context.Target = target;
    context.Field = field;
    g_ui.gridUndoContext[id] = std::move(context);
    return id;
}

// BulkFieldEdit/Undo_RowsThatLeftTheViewAreSent (#2998): a sync can take the changed rows out of the view. The undo
// carries its own values, so they are still written; a plain bulk edit of such a row is still skipped.
static void RegisterUndoRowsThatLeft(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Undo_RowsThatLeftTheViewAreSent");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));
        const std::shared_ptr<const TrackerField> priority = env.App->FindFieldSnapshotById(kPriorityField);
        BULK_REQUIRE(priority != nullptr);
        const std::string gone = "SMAT-9001"; // not in the view
        smatchet::grid::bulk::BulkRowInput row;
        row.IssueId = gone;
        row.Values = {"2"};
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        IM_CHECK_NO_RET(StartBulkFieldEdit(*env.App, g_ui, Pane().id, *priority, {row}, false) == 0);

        row.ConflictBase = "Low";
        row.HasConflictBase = true;
        BulkInverseJob inverse;
        inverse.Target = env.App->LatchPendingActionTargetForPane(Pane().id);
        inverse.EntryId = PushUndoEntryForTest(inverse.Target, *priority, gone, smatchet::grid::undo::Stack::Redo);
        const std::uint64_t job = StartBulkFieldEdit(*env.App, g_ui, Pane().id, *priority, {row}, false, &inverse);
        BULK_REQUIRE(job != 0);
        BULK_REQUIRE(WaitJobDone(ctx, job));
        BULK_REQUIRE(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 1);
        IM_CHECK_STR_EQ_NO_RET(env.Fake->UpdateIssueFieldsCalls().back().IssueId.c_str(), gone.c_str());
        IM_CHECK_NO_RET(smatchet::grid::bulk::Summarize(*FindJob(job)).Saved == 1);

        // What the row shows cannot be read, so the redo expects the value the undo wrote.
        smatchet::grid::undo::Entry redo;
        BULK_REQUIRE(g_ui.gridUndo.TakeNewest(Pane().id, redo, smatchet::grid::undo::Stack::Redo) ==
                     smatchet::grid::undo::History::TakeResult::Taken);
        IM_CHECK_NO_RET(redo.Id == inverse.EntryId);
        IM_CHECK_STR_EQ_NO_RET(redo.Changes.front().AfterDisplay.c_str(), "High");
        g_ui.gridUndoContext.erase(inverse.EntryId);
    };
}

// BulkFieldEdit/SharedName_IsSentAndNotUndoable (#3206): two options have the name a row shows, so the row may hold
// either. Setting one of them is sent, not skipped as "already has this value", and no undo guesses the old one.
static void RegisterSharedNameIsSent(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "SharedName_IsSentAndNotUndoable");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));
        const std::shared_ptr<const TrackerField> priority = env.App->FindFieldSnapshotById(kPriorityField);
        BULK_REQUIRE(priority != nullptr);
        smatchet::grid::bulk::BulkRowInput row;
        std::string shown;
        for (const int index : EditableRows(kFixtureRows)) {
            const std::string name = PriorityOf(*env.App, IdAtRow(index));
            for (const TrackerFieldOption& option : priority->AllowedValueOptions) {
                if (option.Value == name) { // a row saved by an earlier test shows the id
                    row.IssueId = IdAtRow(index);
                    row.Values = {option.Id};
                    shown = name;
                }
            }
        }
        BULK_REQUIRE(!shown.empty());
        IM_CHECK_NO_RET(StartBulkFieldEdit(*env.App, g_ui, Pane().id, *priority, {row}, false) == 0); // unchanged

        TrackerField shared = *priority;
        TrackerFieldOption twin;
        twin.Id = "9001";
        twin.Value = shown;
        shared.AllowedValueOptions.push_back(twin);
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        const std::uint64_t job = StartBulkFieldEdit(*env.App, g_ui, Pane().id, shared, {row}, false);
        BULK_REQUIRE(job != 0);
        BULK_REQUIRE(FindJob(job) != nullptr);
        IM_CHECK_NO_RET(FindJob(job)->UndoEntryId == 0);
        BULK_REQUIRE(WaitJobDone(ctx, job));
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 1);
        IM_CHECK_NO_RET(smatchet::grid::bulk::Summarize(*FindJob(job)).Saved == 1);
    };
}

// BulkFieldEdit/Undo_ToastButtonWaitsForAnUnsavedUndo (#2893): the toast's Undo button acts on one entry. While
// another undo of the pane is still being saved it sends nothing and the entry stays.
static void RegisterUndoToastButtonWaits(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Undo_ToastButtonWaitsForAnUnsavedUndo");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        using smatchet::grid::undo::Stack;
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));
        const std::shared_ptr<const TrackerField> priority = env.App->FindFieldSnapshotById(kPriorityField);
        BULK_REQUIRE(priority != nullptr);
        const PendingActionTarget target = env.App->LatchPendingActionTargetForPane(Pane().id);
        const std::string gone = "SMAT-9002"; // not in the view, so nothing it shows can refuse the undo
        const std::uint64_t entry = PushUndoEntryForTest(target, *priority, gone, Stack::Undo);
        IM_CHECK_NO_RET(g_ui.gridUndo.MarkLanded(entry, gone, priority->Id, "High"));
        const std::uint64_t saving = PushUndoEntryForTest(target, *priority, gone, Stack::Redo);
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();

        UndoGridEntryById(*env.App, g_ui, entry);
        IM_CHECK_NO_RET(g_ui.gridUndo.Contains(entry));
        IM_CHECK_NO_RET(g_ui.queuedFieldEdits.empty() && !g_ui.hasInFlightEdit);

        IM_CHECK_NO_RET(g_ui.gridUndo.MarkLanded(saving, gone, priority->Id, "High")); // saved: the button works
        UndoGridEntryById(*env.App, g_ui, entry);
        IM_CHECK_NO_RET(!g_ui.gridUndo.Contains(entry));
        BULK_REQUIRE(StepUntil(ctx, 600, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }));
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 1);
        g_ui.gridUndo = smatchet::grid::undo::History();
        g_ui.gridUndoContext.clear();
    };
}

// BulkFieldEdit/LongTextSave_DraftGoesOnceTheSaveIsThrough (#3003): the text of a description save stays in the draft
// store until the pipeline has the result, and goes when the edit is saved or in the offline queue.
static void RegisterLongTextSaveDraft(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "LongTextSave_DraftGoesOnceTheSaveIsThrough");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        BucketE::UiTestWriteScope writeScope;
        const auto idle = [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); };
        BULK_REQUIRE(StepUntil(ctx, 600, idle));
        const std::shared_ptr<const TrackerField> summary = env.App->FindFieldSnapshotById("summary");
        BULK_REQUIRE(summary != nullptr);
        PendingFieldEdit edit;
        edit.IssueId = *IdsAtRows(EditableRows(1)).begin();
        edit.Field = *summary;
        edit.Target = env.App->LatchPendingActionTargetForPane(Pane().id);
        edit.LongTextDraftScope = "test-site|" + edit.IssueId + "|summary";
        edit.LongTextDraftBase = "before";
        smatchet::drafts::DraftEntry stored;
        const auto save = [&](const char* text) {
            edit.Values = {text};
            IM_CHECK_NO_RET(smatchet::drafts::Put("longtext", edit.LongTextDraftScope, text, "before"));
            EnqueueGridFieldEdits(g_ui, {edit}, false);
            IM_CHECK_NO_RET(smatchet::drafts::Get("longtext", edit.LongTextDraftScope, stored));
            IM_CHECK_NO_RET(StepUntil(ctx, 600, idle));
            IM_CHECK_NO_RET(!smatchet::drafts::Get("longtext", edit.LongTextDraftScope, stored));
        };
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        save("saved online");
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 1);

        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *env.App, TrackerConnectivityState::TransportDown));
        save("queued offline");
        std::vector<std::int64_t> queued; // never leak the row into a retry or a later test
        for (const PendingFieldEditRecord& rec : env.App->GetPendingFieldEdits()) {
            if (rec.IssueKey == edit.IssueId && rec.FieldId == "summary") {
                queued.push_back(rec.Id);
            }
        }
        IM_CHECK_NO_RET(queued.size() == 1);
        env.App->DeletePendingFieldEdits(queued);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 1);
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *env.App, TrackerConnectivityState::AuthenticatedReachable));
    };
}

// BulkFieldEdit/Labels_ModeToggleGatesApply: the Replace / Add / Remove radios set the request's mode, and Apply stays
// disabled until something is ticked (or, in Replace mode, <clear all> is chosen).
static void RegisterLabelsModeToggle(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Labels_ModeToggleGatesApply");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        const std::set<int> rows = EditableRows(4);
        SelectRows(rows);
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();

        BULK_REQUIRE(OpenBulkPopup(ctx, "Labels", 4, *rows.begin(), kLabelsKey));
        const BulkEditPopupRequest& req = g_ui.bulkEditPopupRequest;
        IM_CHECK_NO_RET(req.Mode == smatchet::grid::bulk::BulkMode::Replace);
        IM_CHECK_NO_RET(PopupItemExists(ctx, ReplaceModeRef()));
        IM_CHECK_NO_RET(PopupItemDisabled(ctx, PickApplyRef())); // nothing ticked yet

        ctx->ItemClick(AddModeRef().c_str());
        ctx->Yield(2);
        IM_CHECK_NO_RET(req.Mode == smatchet::grid::bulk::BulkMode::Add);
        IM_CHECK_NO_RET(PopupItemDisabled(ctx, PickApplyRef()));

        ctx->ItemClick(RemoveModeRef().c_str());
        ctx->Yield(2);
        IM_CHECK_NO_RET(req.Mode == smatchet::grid::bulk::BulkMode::Remove);

        ctx->ItemClick(ReplaceModeRef().c_str());
        ctx->Yield(2);
        IM_CHECK_NO_RET(req.Mode == smatchet::grid::bulk::BulkMode::Replace);

        // A ticked label enables Apply in every mode.
        ctx->KeyChars("zeta");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK_NO_RET(PopupItemEnabled(ctx, PickApplyRef()));
        ctx->ItemClick(AddModeRef().c_str());
        ctx->Yield(2);
        IM_CHECK_NO_RET(PopupItemEnabled(ctx, PickApplyRef()));

        // Cancel closes the request and sends nothing.
        ctx->ItemClick(PickCancelRef().c_str());
        ctx->Yield(3);
        IM_CHECK_NO_RET(!g_ui.bulkEditPopupRequest.Active);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore);
        SelectRows({});
    };
}

// BulkFieldEdit/Labels_AddModeMergesIntoEachRow: type a new label, tick it with Enter, switch to Add, press Apply.
// Every row keeps the labels it had and gains the new one.
static void RegisterLabelsAddMode(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Labels_AddModeMergesIntoEachRow");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SmatchetToastManager::Instance().ClearHistory();

        const std::set<int> rows = EditableRows(4);
        SelectRows(rows);
        const std::set<std::string> selectedIds = IdsAtRows(rows);
        IM_CHECK_NO_RET(selectedIds.size() == 4);
        std::map<std::string, std::set<std::string>> before;
        for (const std::string& id : selectedIds) {
            before[id] = LabelsOf(*env.App, id);
        }
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        const std::uint64_t jobId = g_ui.nextBulkJobId;

        BULK_REQUIRE(OpenBulkPopup(ctx, "Labels", 4, *rows.begin(), kLabelsKey));
        ctx->ItemClick(AddModeRef().c_str());
        ctx->Yield(2);
        ctx->KeyChars("beta");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        {
            const BulkEditPopupRequest& req = g_ui.bulkEditPopupRequest;
            IM_CHECK_NO_RET(req.Active);
            IM_CHECK_NO_RET(req.Picked.size() == 1 && req.Picked.front() == "beta");
            IM_CHECK_NO_RET(FindJob(jobId) == nullptr); // Enter ticked the label; nothing was sent yet
        }
        BULK_REQUIRE(PopupItemExists(ctx, PickApplyRef()));
        ctx->ItemClick(PickApplyRef().c_str());
        ctx->Yield(2);
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));

        const BulkSummary summary = smatchet::grid::bulk::Summarize(*FindJob(jobId));
        IM_CHECK_NO_RET(summary.Total == 4);
        IM_CHECK_NO_RET(summary.Saved == 4);
        IM_CHECK_NO_RET(summary.Failed == 0);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 4);
        for (std::size_t i = callsBefore; i < env.Fake->UpdateIssueFieldsCalls().size(); ++i) {
            const auto& call = env.Fake->UpdateIssueFieldsCalls()[i];
            std::set<std::string> want = before[call.IssueId]; // Add keeps what the row had, plus the new label
            want.insert("beta");
            IM_CHECK_NO_RET(SentValues(call.Fields) == want);
        }
        for (const std::string& id : selectedIds) {
            std::set<std::string> want = before[id];
            want.insert("beta");
            IM_CHECK_NO_RET(LabelsOf(*env.App, id) == want);
        }
        const ToastHistoryEntry* toast = toast_ui_test::FindToastTitled(BulkToastTitle("Labels"));
        IM_CHECK_NO_RET(toast != nullptr);
        SelectRows({});
    };
}

// BulkFieldEdit/Labels_OffersTheFieldsOwnLabels: a label the tracker lists is offered although no row carries it. Were
// it missing, Enter would make a new label of the typed part.
static void RegisterLabelsOfTheField(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Labels_OffersTheFieldsOwnLabels");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        const std::set<int> rows = EditableRows(2);
        SelectRows(rows);
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();

        BULK_REQUIRE(OpenBulkPopup(ctx, "Labels", 2, *rows.begin(), kLabelsKey));
        PickByTyping(ctx, "omega");
        IM_CHECK_NO_RET(g_ui.bulkEditPopupRequest.Picked == std::vector<std::string>{"omega-team"});

        ctx->ItemClick(PickCancelRef().c_str());
        ctx->Yield(3);
        IM_CHECK_NO_RET(!g_ui.bulkEditPopupRequest.Active);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore);
        SelectRows({});
    };
}

// BulkFieldEdit/Labels_RemoveModeSkipsRowsWithoutTheLabel: Remove "alpha" from four rows. Rows that hold it are saved
// without it; the others have nothing to remove, so they are skipped and not sent.
static void RegisterLabelsRemoveMode(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Labels_RemoveModeSkipsRowsWithoutTheLabel");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);

        const std::set<int> rows = RowsByLabel(*env.App, "alpha", 2, 2);
        IM_CHECK_NO_RET(rows.size() == 4); // fixture must offer 2 alpha holders + 2 other rows
        SelectRows(rows);
        const std::set<std::string> selectedIds = IdsAtRows(rows);
        std::set<std::string> holders;
        std::map<std::string, std::set<std::string>> before;
        for (const std::string& id : selectedIds) {
            before[id] = LabelsOf(*env.App, id);
            if (before[id].count("alpha") != 0) {
                holders.insert(id);
            }
        }
        IM_CHECK_NO_RET(!holders.empty() && holders.size() < selectedIds.size()); // the fixture mixes both kinds
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        const std::uint64_t jobId = g_ui.nextBulkJobId;

        BULK_REQUIRE(OpenBulkPopup(ctx, "Labels", 4, *rows.begin(), kLabelsKey));
        ctx->ItemClick(RemoveModeRef().c_str());
        ctx->Yield(2);
        ctx->KeyChars("alpha");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        BULK_REQUIRE(PopupItemExists(ctx, PickApplyRef()));
        ctx->ItemClick(PickApplyRef().c_str());
        ctx->Yield(2);
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));

        const BulkSummary summary = smatchet::grid::bulk::Summarize(*FindJob(jobId));
        IM_CHECK_NO_RET(summary.Saved == static_cast<int>(holders.size()));
        IM_CHECK_NO_RET(summary.Skipped == static_cast<int>(selectedIds.size() - holders.size()));
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + holders.size());
        for (std::size_t i = callsBefore; i < env.Fake->UpdateIssueFieldsCalls().size(); ++i) {
            const auto& call = env.Fake->UpdateIssueFieldsCalls()[i];
            IM_CHECK_NO_RET(holders.count(call.IssueId) == 1);
            std::set<std::string> want = before[call.IssueId]; // what the backend got: the row's labels minus alpha
            want.erase("alpha");
            IM_CHECK_NO_RET(call.Fields.contains("values")); // an empty `want` must not match a missing payload
            IM_CHECK_NO_RET(SentValues(call.Fields) == want);
        }
        for (const std::string& id : selectedIds) {
            std::set<std::string> want = before[id];
            want.erase("alpha");
            IM_CHECK_NO_RET(LabelsOf(*env.App, id) == want);
        }
        SelectRows({});
    };
}

// BulkFieldEdit/CellMenu_EscClosesItAndKeepsTheSelection: ImGui closes a plain popup before the grid sees the frame, so
// the grid must not read the same Esc as "clear the selection". The next Esc, with nothing open, does clear it.
static void RegisterCellMenuEsc(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "CellMenu_EscClosesItAndKeepsTheSelection");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        ctx->SetRef(kGridWindow);
        const std::set<int> rows = FirstRows(3);
        SelectRows(rows);
        const auto popupOpen = [] {
            return ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        };
        BULK_REQUIRE(RightClickCell(ctx, kPriorityKey, 1));
        BULK_REQUIRE(popupOpen());

        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!popupOpen());
        IM_CHECK_NO_RET(Pane().gridState.RectSel.Rows == rows);

        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(Pane().gridState.RectSel.Rows.empty());
    };
}

// BulkFieldEdit/CellEditable_AsksThePanesOwnTracker: two trackers can hold the same issue id. The one that forbids the
// edit decides only for a pane that shows it, whichever pane has the focus.
static void RegisterCellEditableAsksOwnTracker(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "CellEditable_AsksThePanesOwnTracker");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        const std::string deniedId = "SMAT-12";
        env.Fake->SetIssueEditMetaSuccess(deniedId, {{kPriorityField, false}});
        BULK_REQUIRE(env.App->EnsureIssueEditMetaLoaded(deniedId).has_value());

        GridPane pane;
        pane.filteredIndices = {0};
        std::vector<CachedTicket> tickets(1);
        tickets[0].id = deniedId;
        std::vector<TicketGridColumn> columns(1);
        columns[0].ColumnKind = TicketGridColumn::Kind::FieldValue;
        columns[0].FieldId = kPriorityField;
        columns[0].Plan = TicketGridColumn::RenderPlan::SingleSelect;
        columns[0].NeedsAllowEditsCheck = true;
        const TrackerFieldCatalogIndex catalog(std::vector<TrackerField>{});
        const TrackerConnectivityBannerForUi banner{};
        std::vector<PendingFieldEdit> pendingEdits;
        bool sortChanged = false;
        bool cellClicked = false;
        bool insideTable = false;
        std::uint64_t sortSig = 0;
        ActiveProjectDrawCtx draw{*env.App, g_ui,  pane,        tickets,      catalog,     columns,     banner, nullptr,
                                  false,    false, sortChanged, pendingEdits, cellClicked, insideTable, sortSig};

        // The focused pane's tracker forbids the edit ...
        draw.cacheBackendKey = env.App->FocusedCacheBackendKey();
        IM_CHECK_NO_RET(!GridCellEditable(draw, 0, 0));
        // ... and says nothing about the same id in a pane on another tracker.
        draw.cacheBackendKey = "Jira|other-site.example.invalid";
        IM_CHECK_NO_RET(GridCellEditable(draw, 0, 0));
    };
}

#if defined(SMATCHET_WITH_LUA_AUTOMATION)
// BulkFieldEdit/LuaCell_TakesTheDrawingPanesPermission: a Lua cell renderer is told read_only from the answer of the
// pane that draws it, and never from the focused pane's tracker, which here forbids the edit.
static void RegisterLuaCellPermission(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "LuaCell_TakesTheDrawingPanesPermission");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        const std::string field = "lua_permission_probe";
        CachedTicket ticket;
        ticket.id = "SMAT-9999"; // not a grid row: its other fields stay forbidden for the rest of the run
        env.Fake->SetIssueEditMetaSuccess(ticket.id, {{field, false}});
        BULK_REQUIRE(env.App->EnsureIssueEditMetaLoaded(ticket.id).has_value());
        IM_CHECK_NO_RET(!env.App->CanEditFieldForIssue(ticket.id, field));

        // The renderer draws nothing; it takes the cell only when the cell is editable, so the return value tells.
        std::string error;
        std::string summary;
        BULK_REQUIRE(env.App->ExecuteLuaConsoleSnippet(
            "register_field_display_cached('" + field +
                "', function(id, field_id, raw, width, read_only) return not read_only end)",
            error, summary));
        IM_CHECK_NO_RET(env.App->TryRenderCachedLuaField(field, ticket, "x", 80.0f, nullptr, true));
        IM_CHECK_NO_RET(!env.App->TryRenderCachedLuaField(field, ticket, "x", 80.0f, nullptr, false));
        IM_CHECK_NO_RET(
            env.App->ExecuteLuaConsoleSnippet("unregister_field_display_cached('" + field + "')", error, summary));
    };
}
#endif

// BulkFieldEdit/GridSearchFocusRequestKeepsDialogOpen: grid.search.focus (Ctrl+F or /) asks the grid header to take the
// caret. While a popup is open the request is dropped: focusing the grid window would close the bulk dialog.
static void RegisterGridSearchFocusKeepsModal(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "GridSearchFocusRequestKeepsDialogOpen");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        const std::set<int> rows = EditableRows(3);
        SelectRows(rows);

        BULK_REQUIRE(OpenBulkPopup(ctx, "Labels", 3, *rows.begin(), kLabelsKey));
        g_ui.focusedPane().gridSearchFocusFramesLeft = 3; // what grid.search.focus sets
        ctx->Yield(4);
        IM_CHECK_NO_RET(g_ui.bulkEditPopupRequest.Active);
        IM_CHECK_NO_RET(PopupItemExists(ctx, PickApplyRef())); // the dialog is still drawn

        ctx->ItemClick(PickCancelRef().c_str());
        ctx->Yield(3);
        IM_CHECK_NO_RET(!g_ui.bulkEditPopupRequest.Active);
        SelectRows({});
    };
}

// BulkFieldEdit/Labels_EnterInTickBoxListKeepsModalOpen: the first Enter in the modal's tick-box list ticks the match
// and leaves the dialog open with its picks (the shared dropdown used to close the modal on Enter and lose them); the
// next Enter, with no row left to act on, finishes the list, and the dialog treats that as Apply.
static void RegisterLabelsEnterKeepsModal(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Labels_EnterInTickBoxListKeepsModalOpen");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        const std::set<int> rows = EditableRows(3);
        SelectRows(rows);
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        const std::uint64_t jobId = g_ui.nextBulkJobId;

        BULK_REQUIRE(OpenBulkPopup(ctx, "Labels", 3, *rows.begin(), kLabelsKey));
        ctx->KeyChars("gam");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        {
            const BulkEditPopupRequest& req = g_ui.bulkEditPopupRequest;
            IM_CHECK_NO_RET(req.Active);
            IM_CHECK_NO_RET(req.CurrentStage == BulkEditPopupRequest::Stage::Pick);
            IM_CHECK_NO_RET(req.Picked.size() == 1 && req.Picked.front() == "gamma");
            IM_CHECK_NO_RET(PopupItemExists(ctx, PickApplyRef())); // the dialog is still drawn
            IM_CHECK_NO_RET(FindJob(jobId) == nullptr);
            IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore);
        }

        // A pick already made and nothing new matched: Enter only finishes the list, which applies the pick.
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));
        const BulkSummary summary = smatchet::grid::bulk::Summarize(*FindJob(jobId));
        IM_CHECK_NO_RET(summary.Saved == 3);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 3);
        IM_CHECK_NO_RET(!g_ui.bulkEditPopupRequest.Active);
        SelectRows({});
    };
}

// BulkFieldEdit/Labels_EnterWithNothingTickedKeepsModalOpen: Enter in an empty tick-box list has nothing to apply, so
// the dialog stays open and sends nothing.
static void RegisterLabelsEnterNothingTicked(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Labels_EnterWithNothingTickedKeepsModalOpen");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        const std::set<int> rows = EditableRows(3);
        SelectRows(rows);
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        const std::uint64_t jobId = g_ui.nextBulkJobId;

        BULK_REQUIRE(OpenBulkPopup(ctx, "Labels", 3, *rows.begin(), kLabelsKey));
        for (int pass = 0; pass < 2; ++pass) { // Replace, then Add
            ctx->KeyPress(ImGuiKey_Enter);
            ctx->Yield(3);
            IM_CHECK_NO_RET(g_ui.bulkEditPopupRequest.Active);
            IM_CHECK_NO_RET(g_ui.bulkEditPopupRequest.Picked.empty());
            IM_CHECK_NO_RET(PopupItemExists(ctx, PickApplyRef()));
            IM_CHECK_NO_RET(FindJob(jobId) == nullptr);
            IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore);
            if (pass == 0) {
                ctx->ItemClick(AddModeRef().c_str());
                ctx->Yield(2);
            }
        }

        ctx->ItemClick(PickCancelRef().c_str());
        ctx->Yield(3);
        IM_CHECK_NO_RET(!g_ui.bulkEditPopupRequest.Active);
        SelectRows({});
    };
}

// BulkFieldEdit/Status_OffersOnlyMovesEveryRowAllows: the status picker lists the moves every selected row can make, as
// one ticket's status combo does for itself, not every status of the catalog. Three rows script different moves; only
// "Done" is common to all of them.
static void RegisterStatusCommonMoves(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Status_OffersOnlyMovesEveryRowAllows");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        // Status and summary only: a third column would push the status cell toward the edge the clicks must reach.
        BULK_REQUIRE(ShowStatusAndSummary(ctx, env.App));

        const std::set<int> rows = FirstRows(3);
        SelectRows(rows);
        std::vector<std::string> ids;
        for (int row : rows) {
            ids.push_back(IdAtRow(row));
        }
        BULK_REQUIRE(ids.size() == 3 && !ids[0].empty() && !ids[1].empty() && !ids[2].empty());
        const auto move = [](const char* id, const char* name) {
            TrackerFieldOption option;
            option.Id = id;
            option.Value = name;
            return option;
        };
        env.Fake->SetSupportsIssueTransitions(true);
        env.Fake->SetIssueTransitions(ids[0], {move("11", "In Progress"), move("21", "Done"), move("31", "Closed")});
        env.Fake->SetIssueTransitions(ids[1], {move("11", "In Progress"), move("21", "Done")});
        env.Fake->SetIssueTransitions(ids[2], {move("21", "Done"), move("31", "Closed")});

        BULK_REQUIRE(OpenBulkPopup(ctx, "Status", 3, *rows.begin(), kStatusKey));
        BULK_REQUIRE(StepUntil(ctx, 300, [&] { return env.Fake->FetchIssueTransitionsCalls() >= 3; })); // one per row
        // Until every row's answer is live: the picker refreshes every few frames, and a catalog list would match too.
        BULK_REQUIRE(StepUntil(ctx, 300, [] {
            const BulkEditPopupRequest::StatusPickCache& c = g_ui.bulkEditPopupRequest.StatusCache;
            return c.Applicable && c.From == smatchet::statuscombo::StatusOptionsSource::Live;
        }));
        const std::uint64_t jobId = g_ui.nextBulkJobId;
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();

        // "Closed" is a move of two rows only: no match in the list, so Enter picks nothing and the picker stays open.
        ctx->KeyChars("Clos");
        ctx->Yield(3);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK_NO_RET(g_ui.bulkEditPopupRequest.Active);
        IM_CHECK_NO_RET(FindJob(jobId) == nullptr);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore);

        // "Done" is common: the same filter box now finds it, and the pick moves all three rows.
        ctx->KeyPress(ImGuiKey_Backspace, 4);
        PickByTyping(ctx, "Done");
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));
        const smatchet::grid::bulk::BulkSummary summary = smatchet::grid::bulk::Summarize(*FindJob(jobId));
        IM_CHECK_NO_RET(summary.Total == 3);
        IM_CHECK_NO_RET(summary.Saved == 3);
        IM_CHECK_NO_RET(summary.Failed == 0);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 3);
        SelectRows({});
    };
}

// BulkFieldEdit/Status_AsksTheRowsTrackerWhileAnotherPaneIsFocused (#2489): the bulk status picker asks the tracker of
// the pane its rows are in. The focused pane is on GitHub, which has no transitions, so asking the focused tracker
// would answer "not applicable" and fetch nothing.
static void RegisterStatusPickerAsksRowsTracker(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Status_AsksTheRowsTrackerWhileAnotherPaneIsFocused");
    t->GuiFunc = HoldPaneFocusGuiFunc;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        const std::shared_ptr<ITrackerBackend> keepJira = env.App->BackendShared(); // env.Fake points into it
        BucketE::UiTestWriteScope writeScope;
        two_tracker::GitHubPane gitHub;
        const bool ready = SetupTwoTrackers(ctx, env, gitHub);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            const std::set<int> rows = {6, 7,
                                        8}; // no other case asks about these: a cached answer would hide the fetch
            SelectRows(rows);
            const std::set<std::string> ids = IdsAtRows(rows);
            const bool open = OpenBulkPopup(ctx, "Status", 3, *rows.begin(), kStatusKey);
            IM_CHECK_NO_RET(open);
            const auto before = env.Fake->FetchIssueTransitionsCalls();
            IM_CHECK_NO_RET(
                FocusGitHubThenOfferMoves(ctx, env, gitHub, std::vector<std::string>(ids.begin(), ids.end())));
            IM_CHECK_NO_RET(StepUntil(ctx, 300, [&] { return env.Fake->FetchIssueTransitionsCalls() >= before + 3; }));
            IM_CHECK_NO_RET(StepUntil(ctx, 300, [] {
                const BulkEditPopupRequest::StatusPickCache& c = g_ui.bulkEditPopupRequest.StatusCache;
                return c.Applicable && c.From == smatchet::statuscombo::StatusOptionsSource::Live;
            }));
            IM_CHECK_NO_RET(g_ui.bulkEditPopupRequest.Active && g_ui.focusedPaneId == gitHub.Id());
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(2);
        }
        g_heldPane = nullptr;
        SelectRows({});
        IM_CHECK_NO_RET(gitHub.Close(ctx, *env.App));
    };
}

// BulkFieldEdit/StatusCombo_AsksTheRowsTrackerWhileAnotherPaneIsFocused (#2489): the same for one cell's status combo.
static void RegisterStatusComboAsksRowsTracker(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "StatusCombo_AsksTheRowsTrackerWhileAnotherPaneIsFocused");
    t->GuiFunc = HoldPaneFocusGuiFunc;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        const std::shared_ptr<ITrackerBackend> keepJira = env.App->BackendShared(); // env.Fake points into it
        BucketE::UiTestWriteScope writeScope;
        two_tracker::GitHubPane gitHub;
        const bool ready = SetupTwoTrackers(ctx, env, gitHub);
        IM_CHECK_NO_RET(ready);
        const int kRow = 5; // no other case asks about it: a cached answer would hide the fetch
        ImVec2 cell;
        const bool onScreen = ready && CellCenter(ctx, kStatusKey, kRow, &cell);
        IM_CHECK_NO_RET(onScreen);
        if (onScreen) {
            SelectRows({});
            const std::string id = IdAtRow(kRow);
            // The click comes second: a focus switch closes an open combo, but a cell clicked in a pane that is not
            // focused yet opens its combo while the other pane still is.
            IM_CHECK_NO_RET(FocusGitHubThenOfferMoves(ctx, env, gitHub, {id}));
            const auto before = env.Fake->FetchIssueTransitionsCalls();
            const int popupsBefore = GImGui->OpenPopupStack.Size;
            ctx->MouseMoveToPos(cell);
            ctx->MouseClick(ImGuiMouseButton_Left);
            IM_CHECK_NO_RET(StepUntil(ctx, 300, [&] { return env.Fake->FetchIssueTransitionsCalls() > before; }));
            IM_CHECK_NO_RET(GImGui->OpenPopupStack.Size > popupsBefore && g_ui.focusedPaneId == gitHub.Id());
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(2);
        }
        g_heldPane = nullptr;
        IM_CHECK_NO_RET(gitHub.Close(ctx, *env.App));
    };
}

// BulkFieldEdit/Status_NoCommonMoveOffersNoneOfThem: two rows script moves that share nothing (the rows' own status,
// Open, aside), so neither "In Progress" nor "Closed" is offered and an Enter on either picks nothing.
static void RegisterStatusNoCommonMove(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Status_NoCommonMoveOffersNoneOfThem");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        BULK_REQUIRE(ShowStatusAndSummary(ctx, env.App));

        const std::set<int> rows = FirstRows(2);
        SelectRows(rows);
        std::vector<std::string> ids;
        for (int row : rows) {
            ids.push_back(IdAtRow(row));
        }
        BULK_REQUIRE(ids.size() == 2 && !ids[0].empty() && !ids[1].empty());
        const auto move = [](const char* id, const char* name) {
            TrackerFieldOption option;
            option.Id = id;
            option.Value = name;
            return option;
        };
        env.Fake->SetSupportsIssueTransitions(true);
        env.Fake->SetIssueTransitions(ids[0], {move("11", "In Progress")});
        env.Fake->SetIssueTransitions(ids[1], {move("31", "Closed")});

        BULK_REQUIRE(OpenBulkPopup(ctx, "Status", 2, *rows.begin(), kStatusKey));
        BULK_REQUIRE(StepUntil(ctx, 300, [&] { return env.Fake->FetchIssueTransitionsCalls() >= 2; }));
        // Until every row's answer is live: the picker refreshes every few frames, and a catalog list would match too.
        BULK_REQUIRE(StepUntil(ctx, 300, [] {
            const BulkEditPopupRequest::StatusPickCache& c = g_ui.bulkEditPopupRequest.StatusCache;
            return c.Applicable && c.From == smatchet::statuscombo::StatusOptionsSource::Live;
        }));
        const std::uint64_t jobId = g_ui.nextBulkJobId;
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        for (const char* typed : {"Prog", "Clos"}) {
            ctx->KeyChars(typed);
            ctx->Yield(3);
            ctx->KeyPress(ImGuiKey_Enter);
            ctx->Yield(3);
            IM_CHECK_NO_RET(g_ui.bulkEditPopupRequest.Active);
            IM_CHECK_NO_RET(FindJob(jobId) == nullptr);
            ctx->KeyPress(ImGuiKey_Backspace, static_cast<int>(std::string(typed).size()));
        }
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore);
        g_ui.bulkEditPopupRequest.Active = false;
        SelectRows({});
    };
}

// BulkFieldEdit/Status_OfflineOffersWhatIsRemembered: with the tracker unreachable no transitions are asked for, and
// the picker still lists options (the remembered workflow or the catalog, never an empty list) with a cue that says
// the list is not live, so the rows can still be queued.
static void RegisterStatusOfflineCatalog(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Status_OfflineOffersWhatIsRemembered");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        BULK_REQUIRE(ShowStatusAndSummary(ctx, env.App));

        const std::set<int> rows = FirstRows(3);
        SelectRows(rows);
        env.Fake->SetSupportsIssueTransitions(true);
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *env.App, TrackerConnectivityState::TransportDown));
        const std::size_t fetchesBefore = env.Fake->FetchIssueTransitionsCalls();

        BULK_REQUIRE(OpenBulkPopup(ctx, "Status", 3, *rows.begin(), kStatusKey));
        ctx->Yield(15);                                                           // past the picker's refresh interval
        IM_CHECK_NO_RET(env.Fake->FetchIssueTransitionsCalls() == fetchesBefore); // offline: nothing is asked for
        const BulkEditPopupRequest::StatusPickCache& cache = g_ui.bulkEditPopupRequest.StatusCache;
        IM_CHECK_NO_RET(g_ui.bulkEditPopupRequest.StatusQueries.size() == 3);
        IM_CHECK_NO_RET(cache.Valid && cache.Applicable);
        IM_CHECK_NO_RET(!cache.Options.empty()); // the rows' current status is always offered
        IM_CHECK_NO_RET(cache.From != smatchet::statuscombo::StatusOptionsSource::Live);
        IM_CHECK_NO_RET(cache.Freshness != smatchet::offline::DataFreshness::Fresh);
        g_ui.bulkEditPopupRequest.Active = false;
        SelectRows({});
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *env.App, TrackerConnectivityState::AuthenticatedReachable));
    };
}

// BulkFieldEdit/Status_LargeSelectionFetchesOncePerGroup: above a handful of rows the picker asks the tracker about
// one row per (project, issue type, status) group, not one per row; the fixture's twelve rows hold two groups (eleven
// Tasks and one Bug, all Open).
static void RegisterStatusFetchesPerGroup(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Status_LargeSelectionFetchesOncePerGroup");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        BULK_REQUIRE(ShowStatusAndSummary(ctx, env.App));

        const std::set<int> rows = FirstRows(12);
        SelectRows(rows);
        BULK_REQUIRE(rows.size() == 12);
        TrackerFieldOption done;
        done.Id = "21";
        done.Value = "Done";
        env.Fake->SetSupportsIssueTransitions(true);
        for (int row : rows) {
            env.Fake->SetIssueTransitions(IdAtRow(row), {done});
        }
        const std::size_t fetchesBefore = env.Fake->FetchIssueTransitionsCalls();

        BULK_REQUIRE(OpenBulkPopup(ctx, "Status", 12, *rows.begin(), kStatusKey));
        BULK_REQUIRE(StepUntil(ctx, 300, [] {
            const BulkEditPopupRequest::StatusPickCache& c = g_ui.bulkEditPopupRequest.StatusCache;
            return c.Applicable && !c.Options.empty();
        }));
        ctx->Yield(40); // several refresh passes: nothing more may be asked for
        const std::size_t fetches = env.Fake->FetchIssueTransitionsCalls() - fetchesBefore;
        IM_CHECK_NO_RET(fetches >= 1);
        IM_CHECK_NO_RET(fetches <= 2); // the Task group and the Bug group, never one per row
        g_ui.bulkEditPopupRequest.Active = false;
        SelectRows({});
    };
}

// The cell range rows `r0`..`r1` x drawn columns `c0`..`c1`, as a Shift+drag over data cells makes it (no whole rows).
void SelectRange(int r0, int c0, int r1, int c1) {
    GridRectSelection& sel = Pane().gridState.RectSel;
    sel.ClearAll();
    sel.KeepIssueIds.clear();
    sel.KeepRows.clear();
    std::vector<std::string> ids;
    for (int row = 0; row < static_cast<int>(Pane().filteredIndices.size()); ++row) {
        ids.push_back(IdAtRow(row));
    }
    const std::vector<std::string>& columns = DrawnKeys();
    sel.SetRange(
        r0, c0, r1, c1, static_cast<int>(ids.size()),
        [&ids](int row) -> const std::string& { return ids[static_cast<std::size_t>(row)]; },
        static_cast<int>(columns.size()),
        [&columns](int col) -> const std::string& { return columns[static_cast<std::size_t>(col)]; });
    sel.SortSignature = CurrentSortSignature();
}

// The clipboard text, split into lines (no trailing newline is expected).
std::vector<std::string> ClipboardLines() {
    const char* text = ImGui::GetClipboardText();
    std::vector<std::string> lines;
    std::string current;
    for (const char* p = text != nullptr ? text : ""; *p != '\0'; ++p) {
        if (*p == '\n') {
            lines.push_back(current);
            current.clear();
        } else {
            current.push_back(*p);
        }
    }
    lines.push_back(current);
    return lines;
}

std::vector<std::string> NonEmpty(const std::vector<std::string>& lines) {
    std::vector<std::string> out;
    for (const std::string& line : lines) {
        if (!line.empty()) {
            out.push_back(line);
        }
    }
    return out;
}

// BulkFieldEdit/Menu_ItemShownForMultiRowCellRange: a cell range over two or more rows offers the item for the clicked
// column (the whole range's rows), and nothing else does.
static void RegisterMenuItemRange(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Menu_ItemShownForMultiRowCellRange");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        const int priorityCol = IndexOfKey(kPriorityKey);
        const int summaryCol = IndexOfKey(kSummaryKey);
        BULK_REQUIRE(priorityCol >= 0 && summaryCol >= 0);

        // Three rows of the priority column: offered on any of them, for three rows.
        SelectRange(1, priorityCol, 3, priorityCol);
        IM_CHECK_NO_RET(Pane().gridState.RectSel.Rows.empty()); // a range, not whole rows
        IM_CHECK_NO_RET(MenuOffersBulkItem(ctx, kPriorityKey, 2, "Priority", 3));
        IM_CHECK_NO_RET(MenuOffersBulkItem(ctx, kPriorityKey, 1, "Priority", 3));
        // A row below the range, and a column outside it: no item.
        IM_CHECK_NO_RET(!MenuOffersBulkItem(ctx, kPriorityKey, 6, "Priority", 3));
        IM_CHECK_NO_RET(!MenuOffersBulkItem(ctx, kSummaryKey, 2, "Summary", 3));
        // The right-click left the range alone.
        IM_CHECK_NO_RET(Pane().gridState.RectSel.Active);

        // A range over two columns offers the clicked column's field, for the range's rows.
        const int lo = priorityCol < summaryCol ? priorityCol : summaryCol;
        const int hi = priorityCol < summaryCol ? summaryCol : priorityCol;
        SelectRange(0, lo, 2, hi);
        IM_CHECK_NO_RET(MenuOffersBulkItem(ctx, kSummaryKey, 1, "Summary", 3));
        IM_CHECK_NO_RET(MenuOffersBulkItem(ctx, kPriorityKey, 1, "Priority", 3));

        // One row of a range, or one cell: no item.
        SelectRange(2, priorityCol, 2, summaryCol);
        IM_CHECK_NO_RET(!MenuOffersBulkItem(ctx, kPriorityKey, 2, "Priority", 1));
        SelectRange(2, priorityCol, 2, priorityCol);
        IM_CHECK_NO_RET(!MenuOffersBulkItem(ctx, kPriorityKey, 2, "Priority", 1));
        SelectRows({});
        Pane().gridState.RectSel.ClearAll();
    };
}

// BulkFieldEdit/Pick_RangeSavesTheRangeRows: four rows of one column picked as a range, "Trivial" in the popup.
static void RegisterPickRange(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Pick_RangeSavesTheRangeRows");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        const int priorityCol = IndexOfKey(kPriorityKey);
        BULK_REQUIRE(priorityCol >= 0);
        SelectRange(0, priorityCol, 3, priorityCol);
        const std::set<std::string> rangeIds = IdsAtRows({0, 1, 2, 3});
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        const std::uint64_t jobId = g_ui.nextBulkJobId;

        BULK_REQUIRE(OpenBulkPopup(ctx, "Priority", 4, 1));
        IM_CHECK_NO_RET(std::set<std::string>(g_ui.bulkEditPopupRequest.IssueIds.begin(),
                                              g_ui.bulkEditPopupRequest.IssueIds.end()) == rangeIds);
        PickByTyping(ctx, "Triv");
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));
        const BulkSummary summary = smatchet::grid::bulk::Summarize(*FindJob(jobId));
        IM_CHECK_NO_RET(summary.Total == 4 && summary.Saved == 4);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 4);
        for (const std::string& id : rangeIds) {
            IM_CHECK_NO_RET(PriorityIs(*env.App, id, "Trivial", "5"));
        }
        Pane().gridState.RectSel.ClearAll();
    };
}

std::string FieldOf(AppController& app, const std::string& issueId, const char* fieldId) {
    const std::shared_ptr<const std::vector<CachedTicket>> tickets = app.GetActiveTicketsSnapshot();
    if (tickets) {
        for (const CachedTicket& ticket : *tickets) {
            if (ticket.id == issueId) {
                return ticket.GetFieldValue(fieldId);
            }
        }
    }
    return std::string();
}

// Opens the bulk popup of a typed field on `rows` selected rows, types `text` (Enter applies) and returns the job id.
std::uint64_t TypeIntoBulkPopup(ImGuiTestContext* ctx, const char* fieldName, int rows, const char* columnKey,
                                const char* text) {
    const std::uint64_t jobId = g_ui.nextBulkJobId;
    if (!OpenBulkPopup(ctx, fieldName, rows, 2, columnKey)) {
        return 0;
    }
    ctx->KeyChars(text);
    ctx->Yield(2);
    ctx->KeyPress(ImGuiKey_Enter);
    ctx->Yield(3);
    return jobId;
}

// BulkFieldEdit/Typed_TextAndDateSaveEveryRow: summary (text) and due date (date) take a typed value on every row.
static void RegisterTypedValues(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Typed_TextAndDateSaveEveryRow");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);

        // Text: five rows, typed value, Enter.
        const std::set<int> rows = EditableRows(5);
        SelectRows(rows);
        const std::set<std::string> ids = IdsAtRows(rows);
        std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        std::uint64_t jobId = TypeIntoBulkPopup(ctx, "Summary", 5, kSummaryKey, "Renamed in bulk");
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));
        IM_CHECK_NO_RET(smatchet::grid::bulk::Summarize(*FindJob(jobId)).Saved == 5);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 5);
        for (const std::string& id : ids) {
            IM_CHECK_NO_RET(FieldOf(*env.App, id, "summary") == "Renamed in bulk");
        }

        // Summary must keep a value (what Delete refuses to empty): an empty box leaves Apply off and Enter writes
        // nothing.
        callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        BULK_REQUIRE(OpenBulkPopup(ctx, "Summary", 5, 2, kSummaryKey));
        IM_CHECK_NO_RET(PopupItemDisabled(ctx, PickApplyRef()));
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK_NO_RET(g_ui.bulkEditPopupRequest.Active);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore);
        ctx->ItemClick(PickCancelRef().c_str());
        ctx->Yield(3);
        IM_CHECK_NO_RET(!g_ui.bulkEditPopupRequest.Active);

        // Date: the cell editor's own picker. Its Apply stays off while the typed date does not read.
        BULK_REQUIRE(RunCommand(ctx, env.App, "view.update",
                                {{"fields", nlohmann::json::array({"priority", "summary", "duedate"})}})
                         .Ok);
        BULK_REQUIRE(StepUntil(ctx, 300, [] { return IndexOfKey(kDueKey) >= 0; }));
        ctx->Yield(10);
        const std::set<int> dateRows = EditableRows(4);
        SelectRows(dateRows);
        const std::set<std::string> dateIds = IdsAtRows(dateRows);
        BULK_REQUIRE(OpenBulkPopup(ctx, "Due date", 4, 2, kDueKey));
        ctx->ItemClick("//$FOCUSED/##typedDate");
        ctx->KeyChars("not a date");
        ctx->Yield(3);
        IM_CHECK_NO_RET(PopupItemDisabled(ctx, "//$FOCUSED/Apply"));
        ctx->KeyPress(ImGuiKey_Enter); // an invalid value is not applied
        ctx->Yield(3);
        IM_CHECK_NO_RET(g_ui.bulkEditPopupRequest.Active);
        ctx->KeyPress(ImGuiKey_A | ImGuiMod_Ctrl);
        ctx->KeyPress(ImGuiKey_Backspace);
        ctx->KeyChars("2027-01-15");
        ctx->Yield(2);
        IM_CHECK_NO_RET(PopupItemEnabled(ctx, "//$FOCUSED/Apply"));
        callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        jobId = g_ui.nextBulkJobId;
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 4);
        for (const std::string& id : dateIds) {
            IM_CHECK_NO_RET(FieldOf(*env.App, id, "duedate").find("2027-01-15") == 0);
        }
        SelectRows({});
    };
}

// True when any update the fake backend saw after `from` carries `needle` in its payload.
bool SawUpdateWith(const smatchet_tests::FakeTrackerClient& fake, std::size_t from, const char* needle) {
    const std::vector<smatchet_tests::UpdateIssueFieldsCall>& calls = fake.UpdateIssueFieldsCalls();
    for (std::size_t i = from; i < calls.size(); ++i) {
        if (calls[i].Fields.dump().find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

// The one value each update after `from` sent (an empty string for a cleared field), in call order. A bulk job sends
// {"values": [...]} per row, so this reads the first entry of each call's `values`.
std::vector<std::string> SentSingleValues(const smatchet_tests::FakeTrackerClient& fake, std::size_t from) {
    std::vector<std::string> values;
    const std::vector<smatchet_tests::UpdateIssueFieldsCall>& calls = fake.UpdateIssueFieldsCalls();
    for (std::size_t i = from; i < calls.size(); ++i) {
        const nlohmann::json& sent = calls[i].Fields;
        const bool hasValue = sent.is_object() && sent.contains("values") && sent["values"].is_array() &&
                              !sent["values"].empty() && sent["values"].front().is_string();
        values.push_back(hasValue ? sent["values"].front().get<std::string>() : std::string());
    }
    return values;
}

// BulkFieldEdit/Typed_DurationAndDateTimeUseCellEditors: an estimate takes the duration box (suggestions list, tolerant
// reading, Clear button) and a date-time takes the cell's full picker, whose time applies to every row.
static void RegisterTypedDurationAndDateTime(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Typed_DurationAndDateTimeUseCellEditors");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        const char* const kEstimateKey = "field:timeoriginalestimate";
        const char* const kStartKey = "field:customfield_10100";
        // Only the two columns this part right-clicks, the date-time one first: the CI window is narrower than a
        // developer's, so a column further right is clipped past the table edge and its cell cannot be clicked.
        BULK_REQUIRE(RunCommand(ctx, env.App, "view.update",
                                {{"fields", nlohmann::json::array({"customfield_10100", "timeoriginalestimate"})}})
                         .Ok);
        BULK_REQUIRE(StepUntil(ctx, 300, [&] { return IndexOfKey(kEstimateKey) >= 0 && IndexOfKey(kStartKey) >= 0; }));
        ctx->Yield(10);

        // The duration box opens its suggestions list on focus, which then holds the focus: address the picker by its
        // id.
        const std::string durationApply = std::string("//###bulk_edit_pick/") +
                                          SmatchetLocalization::Label("grid.bulk.apply", "Apply", "bulk_pick_apply");
        // Duration: an empty box is no value, text that does not read is explained and not applied, "90 m" is read.
        const std::set<int> rows = EditableRows(4);
        SelectRows(rows);
        BULK_REQUIRE(OpenBulkPopup(ctx, "Original Estimate", 4, 2, kEstimateKey));
        IM_CHECK_NO_RET(PopupItemDisabled(ctx, durationApply));
        ctx->KeyChars("xyz");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK_NO_RET(g_ui.bulkEditPopupRequest.Active);
        IM_CHECK_NO_RET(PopupItemDisabled(ctx, durationApply));
        ctx->KeyPress(ImGuiKey_A | ImGuiMod_Ctrl);
        ctx->KeyPress(ImGuiKey_Backspace);
        ctx->KeyChars("90 m");
        ctx->Yield(2);
        IM_CHECK_NO_RET(PopupItemEnabled(ctx, durationApply));
        std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        std::uint64_t jobId = g_ui.nextBulkJobId;
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 4);
        IM_CHECK_NO_RET(SawUpdateWith(*env.Fake, callsBefore, "1h 30m")); // the canonical spelling

        // A number with no unit follows the user's setting, typed for several rows or pasted into one cell.
        {
            struct RestoreSetting {
                bool Saved = g_ui.cfg.BareDurationIsHours;
                ~RestoreSetting() { g_ui.cfg.BareDurationIsHours = Saved; }
            } restore;
            g_ui.cfg.BareDurationIsHours = true;
            SelectRows(rows);
            BULK_REQUIRE(OpenBulkPopup(ctx, "Original Estimate", 4, 2, kEstimateKey));
            ctx->KeyChars("2");
            ctx->Yield(2);
            callsBefore = env.Fake->UpdateIssueFieldsCallCount();
            jobId = g_ui.nextBulkJobId;
            ctx->KeyPress(ImGuiKey_Enter);
            ctx->Yield(3);
            BULK_REQUIRE(FindJob(jobId) != nullptr);
            BULK_REQUIRE(WaitJobDone(ctx, jobId));
            IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 4);
            IM_CHECK_NO_RET(SawUpdateWith(*env.Fake, callsBefore, "2h"));

            SelectRows({});
            callsBefore = env.Fake->UpdateIssueFieldsCallCount();
            ImGui::SetClipboardText("3");
            BULK_REQUIRE(RightClickCell(ctx, kEstimateKey, *rows.begin()));
            ctx->ItemClick(
                (std::string("//$FOCUSED/") + SmatchetLocalization::T("grid.paste.menu_paste", "Paste (Ctrl+V)"))
                    .c_str());
            BULK_REQUIRE(
                StepUntil(ctx, 900, [&] { return env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 1; }));
            IM_CHECK_NO_RET(SawUpdateWith(*env.Fake, callsBefore, "3h"));
            ctx->Yield(10);
        }

        // Date-time: the full picker; the time it shows goes to every row.
        SelectRows(rows);
        BULK_REQUIRE(OpenBulkPopup(ctx, "Start time", 4, 2, kStartKey));
        ctx->ItemClick("//$FOCUSED/##typedDate");
        ctx->KeyChars("2027-01-15");
        ctx->Yield(2);
        callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        jobId = g_ui.nextBulkJobId;
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 4);
        {
            // Every row gets the same full timestamp: the picked date and the one time the picker showed.
            const std::vector<std::string> written = SentSingleValues(*env.Fake, callsBefore);
            IM_CHECK_NO_RET(written.size() == 4);
            for (const std::string& value : written) {
                IM_CHECK_NO_RET(!value.empty() && value == written.front());
            }
            IM_CHECK_NO_RET(!written.empty() && written.front().rfind("2027-01-15T", 0) == 0);
        }

        // Clear: the date-time picker's own Clear button empties the field on every row.
        SelectRows(rows);
        BULK_REQUIRE(OpenBulkPopup(ctx, "Start time", 4, 2, kStartKey));
        callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        jobId = g_ui.nextBulkJobId;
        ctx->ItemClick("//$FOCUSED/Clear");
        ctx->Yield(3);
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 4);
        {
            const std::vector<std::string> cleared = SentSingleValues(*env.Fake, callsBefore);
            IM_CHECK_NO_RET(cleared.size() == 4);
            for (const std::string& value : cleared) {
                IM_CHECK_NO_RET(value.empty());
            }
        }

        // Summary first, so its cell is the one right after the key column and stays on screen in a narrow window.
        BULK_REQUIRE(RunCommand(ctx, env.App, "view.update", {{"fields", nlohmann::json::array({"summary"})}}).Ok);
        BULK_REQUIRE(StepUntil(ctx, 300, [] { return IndexOfKey(kSummaryKey) >= 0; }));
        ctx->Yield(10);

        // Esc cancels the typed-value dialog (nothing typed: the first Esc closes it).
        SelectRows(rows);
        BULK_REQUIRE(OpenBulkPopup(ctx, "Summary", 4, 2, kSummaryKey));
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_NO_RET(!g_ui.bulkEditPopupRequest.Active);

        // A value longer than the old 512-byte box is written whole to every row.
        SelectRows(rows);
        const std::string longText(700, 'x');
        const std::size_t before = env.Fake->UpdateIssueFieldsCallCount();
        const std::uint64_t longJob = TypeIntoBulkPopup(ctx, "Summary", 4, kSummaryKey, longText.c_str());
        BULK_REQUIRE(FindJob(longJob) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, longJob));
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == before + 4);
        IM_CHECK_NO_RET(SawUpdateWith(*env.Fake, before, longText.c_str()));
        SelectRows({});
    };
}

// BulkFieldEdit/Typed_NoClearWhereARowsTypeRequiresTheField (#2910): one selected row's issue type requires the due
// date, so the date picker offers no Clear; without that rule it does.
static void RegisterNoClearOnRequiredType(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Typed_NoClearWhereARowsTypeRequiresTheField");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        ctx->SetRef(kGridWindow);
        BULK_REQUIRE(RunCommand(ctx, env.App, "view.update",
                                {{"fields", nlohmann::json::array({"duedate", "summary", "issuetype"})}})
                         .Ok);
        BULK_REQUIRE(StepUntil(ctx, 300, [] { return IndexOfKey(kDueKey) >= 0; }));
        ctx->Yield(10);
        const std::vector<TrackerField> fields = *env.App->GetAvailableFields();
        const std::set<int> rows = EditableRows(3);
        const std::string anId = *IdsAtRows(rows).begin();
        TrackerIssueTypeCreateMeta meta;
        meta.ProjectKey = anId.substr(0, anId.find('-'));
        meta.IssueTypeName = FieldOf(*env.App, anId, "issuetype");
        meta.RequiredFieldIds.insert("duedate");

        for (const bool required : {false, true}) {
            env.App->SetFieldCatalog(fields, {},
                                     required ? std::vector<TrackerIssueTypeCreateMeta>{meta}
                                              : std::vector<TrackerIssueTypeCreateMeta>(),
                                     std::string());
            ctx->Yield(5);
            SelectRows(rows);
            BULK_REQUIRE(OpenBulkPopup(ctx, "Due date", 3, 2, kDueKey));
            IM_CHECK_NO_RET(ctx->ItemExists("//$FOCUSED/Apply"));
            IM_CHECK_NO_RET(ctx->ItemExists("//$FOCUSED/Clear") == !required);
            ctx->KeyPress(ImGuiKey_Escape);
            BULK_REQUIRE(StepUntil(ctx, 30, [] { return !g_ui.bulkEditPopupRequest.Active; }));
        }
        env.App->SetFieldCatalog(fields, {}, {}, std::string());
        SelectRows({});
        ctx->Yield(5);
    };
}

// BulkFieldEdit/KeyCell_CopyActsOnEverySelectedKey: right-click a selected key -> Copy / Copy link act on all selected
// keys, one per line in row order; an unselected key acts alone; no "Copy raw" on a key cell, one on a data cell.
static void RegisterKeyCellCopy(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "KeyCell_CopyActsOnEverySelectedKey");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        const std::string copyRef = "//$FOCUSED/Copy";
        const std::string linkRef = "//$FOCUSED/Copy link";
        const std::string rawRef = "//$FOCUSED/Copy raw";

        SelectRows({1, 3, 4});
        const std::vector<std::string> expected = {IdAtRow(1), IdAtRow(3), IdAtRow(4)};
        BULK_REQUIRE(RightClickCell(ctx, kIdKey, 3));
        IM_CHECK_NO_RET(!PopupItemExists(ctx, rawRef));
        ctx->ItemClick(copyRef.c_str());
        ctx->Yield(2);
        IM_CHECK_NO_RET(ClipboardLines() == expected);
        IM_CHECK_NO_RET(Pane().gridState.RectSel.Rows.size() == 3); // the right-click left the selection alone

        // The fixture's tracker links every key (https://tracker.test/browse/<key>): one full URL per key, in row
        // order.
        BULK_REQUIRE(RightClickCell(ctx, kIdKey, 4));
        IM_CHECK_NO_RET(PopupItemEnabled(ctx, linkRef));
        ctx->ItemClick(linkRef.c_str());
        ctx->Yield(2);
        const std::vector<std::string> links = ClipboardLines();
        IM_CHECK_NO_RET(links.size() == 3);
        for (std::size_t i = 0; i < links.size() && i < expected.size(); ++i) {
            IM_CHECK_NO_RET(links[i] == "https://tracker.test/browse/" + expected[i]);
        }

        // One selected key, and an unselected one: Copy link is live and copies that key's link alone.
        SelectRows({2});
        BULK_REQUIRE(RightClickCell(ctx, kIdKey, 2));
        IM_CHECK_NO_RET(PopupItemEnabled(ctx, linkRef));
        ctx->ItemClick(linkRef.c_str());
        ctx->Yield(2);
        IM_CHECK_NO_RET(ClipboardLines() == std::vector<std::string>{"https://tracker.test/browse/" + IdAtRow(2)});
        SelectRows({1, 3, 4});

        // A key outside the selection acts alone.
        BULK_REQUIRE(RightClickCell(ctx, kIdKey, 6));
        ctx->ItemClick(copyRef.c_str());
        ctx->Yield(2);
        IM_CHECK_NO_RET(ClipboardLines() == std::vector<std::string>{IdAtRow(6)});

        // A data cell keeps "Copy raw"; inside the selection its "Copy" copies every selected row (the rows' cells,
        // tab-separated), as Ctrl+C does.
        BULK_REQUIRE(RightClickCell(ctx, kPriorityKey, 3));
        IM_CHECK_NO_RET(PopupItemExists(ctx, rawRef));
        ctx->ItemClick(copyRef.c_str());
        ctx->Yield(2);
        const std::vector<std::string> rowLines = NonEmpty(ClipboardLines()); // a grid copy ends each row with "\n"
        IM_CHECK_NO_RET(rowLines.size() == 3);
        for (const std::string& line : rowLines) {
            IM_CHECK_NO_RET(line.find('\t') != std::string::npos);
        }

        // Inside a cell range, "Copy" copies the whole range; a click outside it copies the one cell.
        SelectRows({});
        const int priorityCol = IndexOfKey(kPriorityKey);
        BULK_REQUIRE(priorityCol >= 0);
        SelectRange(0, priorityCol, 2, priorityCol);
        BULK_REQUIRE(RightClickCell(ctx, kPriorityKey, 1));
        ctx->ItemClick(copyRef.c_str());
        ctx->Yield(2);
        IM_CHECK_NO_RET(NonEmpty(ClipboardLines()).size() == 3); // three rows of the one column
        BULK_REQUIRE(RightClickCell(ctx, kPriorityKey, 5));
        ctx->ItemClick(copyRef.c_str());
        ctx->Yield(2);
        IM_CHECK_NO_RET(ClipboardLines().size() == 1);
        Pane().gridState.RectSel.ClearAll();
    };
}

namespace {

// The item labelled `label` in the open menu. The test engine reads a "/" as the end of a path part and leaves it out,
// so one in the label, as in every GitHub key, is escaped.
std::string FocusedItemRef(const std::string& label) {
    std::string ref = "//$FOCUSED/";
    for (const char c : label) {
        if (c == '/') {
            ref += '\\';
        }
        ref += c;
    }
    return ref;
}

std::string WatchItemRef(const std::string& issueId) {
    return FocusedItemRef(SmatchetLocalization::Format("grid.watch.menu", "Watch %s", issueId.c_str()));
}

std::string WatchQueuedItemRef(const std::string& issueId) {
    return FocusedItemRef(SmatchetLocalization::Format("grid.watch.menu_queued", "Watch %s (queued)", issueId.c_str()));
}

// Waits for the toast titled `titleKey` whose text names `words`.
bool WaitForWatchToast(ImGuiTestContext* ctx, const char* titleKey, const char* title, const std::string& words,
                       ToastType type) {
    return StepUntil(ctx, 600, [&] {
        const ToastHistoryEntry* const toast = toast_ui_test::FindToastTitled(SmatchetLocalization::T(titleKey, title));
        return toast != nullptr && toast->Type == type && toast->Message.find(words) != std::string::npos;
    });
}

// Lets the test tracker watch issues, and undoes that and what a KeyCell_Watch test changed, a queued watch included,
// also when it stops early.
struct WatchTestSetup {
    const Env& TestEnv;
    explicit WatchTestSetup(const Env& env) : TestEnv(env) { TestEnv.Fake->EnableCollaboration(true); }
    WatchTestSetup(const WatchTestSetup&) = delete;
    WatchTestSetup& operator=(const WatchTestSetup&) = delete;
    ~WatchTestSetup() {
        TestEnv.Fake->EnableCollaboration(false);
        TestEnv.Fake->SetSupportsWatch(true);
        g_ui.cfg.ReadOnlyMode = false;
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        std::vector<std::int64_t> ids;
        for (const PendingActionRecord& row : TestEnv.App->GetPendingActionsSnapshot()->Pending) {
            ids.push_back(row.Id);
        }
        if (!ids.empty()) {
            TestEnv.App->DiscardPendingActions(ids);
        }
        Pane().gridState.RectSel.ClearAll();
    }
};

} // namespace

// BulkFieldEdit/KeyCell_WatchFollowsTheClickedIssue: "Watch <KEY>" sends one request for the clicked key alone, is
// queued offline and sent on reconnect, is disabled in Read-only mode, and is absent where the tracker cannot do it
// and on a data cell.
static void RegisterKeyCellWatch(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "KeyCell_WatchFollowsTheClickedIssue");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        const WatchTestSetup setup(env);
        BULK_REQUIRE(WaitForConnectivity(ctx, *env.App, TrackerConnectivityState::AuthenticatedReachable));
        BULK_REQUIRE(env.App->GetPendingActionsSnapshot()->Pending.empty());
        ctx->SetRef(kGridWindow);
        const std::size_t before = env.Fake->AddWatcherCalls().size();
        const auto calls = [&env]() { return env.Fake->AddWatcherCalls().size(); };

        // The clicked key alone, also inside a selection.
        SelectRows({1, 3});
        BULK_REQUIRE(RightClickCell(ctx, kIdKey, 3));
        BULK_REQUIRE(PopupItemEnabled(ctx, WatchItemRef(IdAtRow(3))));
        ctx->ItemClick(WatchItemRef(IdAtRow(3)).c_str());
        BULK_REQUIRE(StepUntil(ctx, 600, [&] { return calls() == before + 1; }));
        IM_CHECK_STR_EQ_NO_RET(env.Fake->AddWatcherCalls().back().c_str(), IdAtRow(3).c_str());
        IM_CHECK_NO_RET(WaitForWatchToast(ctx, "grid.watch.sent", "Watching", IdAtRow(3), ToastType::Success));
        SelectRows({});

        // A refusal is shown with the tracker's own words, and nothing is queued.
        env.Fake->EnqueueAddWatcherResult(TrackerErrorInvalidRequest("watching is closed here"));
        BULK_REQUIRE(RightClickCell(ctx, kIdKey, 3));
        ctx->ItemClick(WatchItemRef(IdAtRow(3)).c_str());
        IM_CHECK_NO_RET(
            WaitForWatchToast(ctx, "grid.watch.failed", "Watch failed", "watching is closed here", ToastType::Error));
        IM_CHECK_NO_RET(env.App->GetPendingActionsSnapshot()->Pending.empty());
        const std::size_t sent = calls();

        BULK_REQUIRE(RightClickCell(ctx, kPriorityKey, 3));
        IM_CHECK_NO_RET(!PopupItemExists(ctx, WatchItemRef(IdAtRow(3))));

        g_ui.cfg.ReadOnlyMode = true;
        BULK_REQUIRE(RightClickCell(ctx, kIdKey, 2));
        IM_CHECK_NO_RET(PopupItemDisabled(ctx, WatchItemRef(IdAtRow(2))));
        g_ui.cfg.ReadOnlyMode = false;

        env.Fake->SetSupportsWatch(false);
        BULK_REQUIRE(RightClickCell(ctx, kIdKey, 2));
        IM_CHECK_NO_RET(!PopupItemExists(ctx, WatchItemRef(IdAtRow(2))));
        env.Fake->SetSupportsWatch(true);

        // Offline it waits in the queue, the item says so, and it goes out once on reconnect.
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        BULK_REQUIRE(WaitForConnectivity(ctx, *env.App, TrackerConnectivityState::TransportDown));
        BULK_REQUIRE(RightClickCell(ctx, kIdKey, 2));
        BULK_REQUIRE(PopupItemEnabled(ctx, WatchItemRef(IdAtRow(2))));
        ctx->ItemClick(WatchItemRef(IdAtRow(2)).c_str());
        BULK_REQUIRE(StepUntil(ctx, 600, [&env] { return env.App->GetPendingActionsSnapshot()->Pending.size() == 1; }));
        IM_CHECK_NO_RET(WaitForWatchToast(ctx, "grid.watch.queued", "Watch queued", IdAtRow(2), ToastType::Info));
        IM_CHECK_NO_RET(calls() == sent);
        ctx->Yield(3); // the offline queue panel appears above the grid and pushes the rows down
        BULK_REQUIRE(LiveTicketGrid() != nullptr); // but never out of the window (#3455)
        using SmatchetOfflineQueueActionsUi::TableOuterHeight;
        IM_CHECK_NO_RET(TableOuterHeight(9) < TableOuterHeight(10) && TableOuterHeight(10) == TableOuterHeight(500));
        BULK_REQUIRE(RightClickCell(ctx, kIdKey, 2));
        IM_CHECK_NO_RET(PopupItemDisabled(ctx, WatchQueuedItemRef(IdAtRow(2))));
        ctx->PopupCloseAll();

        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        BULK_REQUIRE(WaitForConnectivity(ctx, *env.App, TrackerConnectivityState::AuthenticatedReachable));
        env.App->RetryOfflineQueuesNow();
        BULK_REQUIRE(StepUntil(ctx, 600, [&env] { return env.App->GetPendingActionsSnapshot()->Pending.empty(); }));
        IM_CHECK_NO_RET(calls() == sent + 1);
        IM_CHECK_STR_EQ_NO_RET(env.Fake->AddWatcherCalls().back().c_str(), IdAtRow(2).c_str());
    };
}

// A key cell drawn by the test itself, for a row that the fixture does not hold.
CachedTicket g_ownKeyRow;

void OwnKeyCellGuiFunc(ImGuiTestContext* /*ctx*/) {
    if (ImGui::Begin("Own key cell", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::Button("Key");
        DrawGridCellRightClickPopups("own-key-cell", g_ownKeyRow.id, std::string(), "ID", g_ownKeyRow.id, std::string(),
                                     SmatchetActiveUiTestAppController(), &g_ui, false, &g_ownKeyRow, nullptr);
    }
    ImGui::End();
}

// BulkFieldEdit/KeyCell_WatchIsNotOfferedForACommit: a commit row is no issue, so its key has no "Watch"; the same cell
// offers it for an issue.
static void RegisterKeyCellWatchCommitRow(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "KeyCell_WatchIsNotOfferedForACommit");
    t->GuiFunc = OwnKeyCellGuiFunc;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        const WatchTestSetup setup(env);
        const std::string copyRef = "//$FOCUSED/Copy";
        for (const bool commit : {true, false}) {
            g_ownKeyRow = CachedTicket();
            g_ownKeyRow.id = commit ? "octo/one@0123456789abcdef" : "octo/one#7";
            g_ownKeyRow.fieldValues["github.kind"] = commit ? "commit" : "issue";
            ctx->PopupCloseAll();
            ctx->WindowFocus("//Own key cell");
            ctx->ItemClick("//Own key cell/Key", ImGuiMouseButton_Right);
            ctx->Yield(3);
            IM_CHECK_NO_RET(PopupItemExists(ctx, copyRef)); // the menu is open
            IM_CHECK_NO_RET(PopupItemExists(ctx, WatchItemRef(g_ownKeyRow.id)) == !commit);
        }
        ctx->PopupCloseAll();
    };
}

// BulkFieldEdit/KeyCell_WatchAsksTheRowsTracker: the watch goes to the tracker of the pane that was clicked while
// another pane is the focused one.
static void RegisterKeyCellWatchOtherPane(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "KeyCell_WatchAsksTheRowsTracker");
    t->GuiFunc = HoldPaneFocusGuiFunc;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        const std::shared_ptr<ITrackerBackend> keepJira = env.App->BackendShared(); // env.Fake points into it
        BucketE::UiTestWriteScope writeScope;
        two_tracker::GitHubPane gitHub;
        const bool ready = SetupTwoTrackers(ctx, env, gitHub);
        IM_CHECK_NO_RET(ready);
        if (ready) {
            const WatchTestSetup setup(env);
            gitHub.Client()->EnableCollaboration(true); // or a watch sent to the wrong tracker would not be counted
            const std::string id = IdAtRow(3);
            const std::size_t before = env.Fake->AddWatcherCalls().size();
            const std::size_t otherBefore = gitHub.Client()->AddWatcherCalls().size();
            IM_CHECK_NO_RET(FocusGitHubThenOfferMoves(ctx, env, gitHub, {id}));
            const bool offered =
                RightClickCell(ctx, kIdKey, 3) && PopupItemEnabled(ctx, WatchItemRef(id)) && !id.empty();
            IM_CHECK_NO_RET(offered && g_ui.focusedPaneId == gitHub.Id());
            if (offered) {
                ctx->ItemClick(WatchItemRef(id).c_str());
                IM_CHECK_NO_RET(StepUntil(ctx, 600, [&] { return env.Fake->AddWatcherCalls().size() == before + 1; }));
                IM_CHECK_NO_RET(env.Fake->AddWatcherCalls().size() > before &&
                                env.Fake->AddWatcherCalls().back() == id);
                IM_CHECK_NO_RET(gitHub.Client()->AddWatcherCalls().size() == otherBefore);
            }
            ctx->PopupCloseAll();
        }
        g_heldPane = nullptr;
        IM_CHECK_NO_RET(gitHub.Close(ctx, *env.App));
    };
}

namespace {

// The "Revert last bulk edit" item of the data-cell menu, for a job over `rows` rows.
std::string RevertBulkItemRef(int rows) {
    return std::string("//$FOCUSED/") +
           SmatchetLocalization::Format("grid.undo.menu_last_bulk", "Revert last bulk edit (%d rows)", rows);
}

// Waits until the panel above the grid lists `count` queued edits. A worker publishes them, and the panel pushes the
// rows down when it appears, so a cell position read before that is stale by the time of the click.
bool WaitForQueuePanel(ImGuiTestContext* ctx, const AppController& app, std::size_t count) {
    const bool listed =
        StepUntil(ctx, 600, [&] { return app.GetOfflineQueueSnapshot()->PendingEdits.size() >= count; });
    ctx->Yield(3); // the panel's first frames
    return listed;
}

// Right-clicks (`columnKey`, `row`) and takes the revert item. Returns the id the revert's job got, 0 when the menu
// does not offer the item.
std::uint64_t RevertLastBulkFromMenu(ImGuiTestContext* ctx, const std::string& columnKey, int row, int rows) {
    if (!RightClickCell(ctx, columnKey, row)) {
        return 0;
    }
    const std::string ref = RevertBulkItemRef(rows);
    if (ctx->ItemInfo(ref.c_str(), ImGuiTestOpFlags_NoError).ID == 0) {
        ctx->PopupCloseAll();
        return 0;
    }
    const std::uint64_t jobId = g_ui.nextBulkJobId;
    ctx->ItemClick(ref.c_str());
    ctx->Yield(3);
    return jobId;
}

// The cached value of `fieldId` for each of `ids`.
std::map<std::string, std::string> FieldsOf(AppController& app, const std::set<std::string>& ids, const char* fieldId) {
    std::map<std::string, std::string> values;
    for (const std::string& id : ids) {
        values[id] = FieldOf(app, id, fieldId);
    }
    return values;
}

} // namespace

// BulkFieldEdit/Revert_MenuTakesBackTheLastBulkEdit: the menu item puts every row's own previous value back even after
// a newer single edit, leaves that edit alone, and Ctrl+Y brings the bulk edit back.
static void RegisterRevertFromMenu(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Revert_MenuTakesBackTheLastBulkEdit");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SmatchetToastManager::Instance().DismissAllLive();

        const std::set<int> rows = EditableRows(4);
        SelectRows(rows);
        const std::set<std::string> ids = IdsAtRows(rows);
        const std::map<std::string, std::string> before = FieldsOf(*env.App, ids, "summary");
        const std::uint64_t jobId = TypeIntoBulkPopup(ctx, "Summary", 4, kSummaryKey, "Renamed for revert");
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));
        const std::map<std::string, std::string> renamed = FieldsOf(*env.App, ids, "summary");

        // A newer single edit on a row outside the job: the menu item still means the bulk edit.
        SelectRows({});
        int other = 0;
        while (rows.count(other) != 0) {
            ++other;
        }
        const std::string otherId = IdAtRow(other);
        ImGui::SetClipboardText("Single edit after");
        BULK_REQUIRE(RightClickCell(ctx, kSummaryKey, other));
        ctx->ItemClick(
            (std::string("//$FOCUSED/") + SmatchetLocalization::T("grid.paste.menu_paste", "Paste (Ctrl+V)")).c_str());
        BULK_REQUIRE(StepUntil(ctx, 900, [&] { return FieldOf(*env.App, otherId, "summary") == "Single edit after"; }));
        ctx->Yield(10);

        const std::uint64_t revertJob = RevertLastBulkFromMenu(ctx, kSummaryKey, other, 4);
        BULK_REQUIRE(revertJob != 0);
        BULK_REQUIRE(FindJob(revertJob) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, revertJob));
        IM_CHECK_NO_RET(FieldsOf(*env.App, ids, "summary") == before);
        IM_CHECK_NO_RET(FieldOf(*env.App, otherId, "summary") == "Single edit after");

        // Ctrl+Y on the grid redoes the reverted bulk edit. The key column takes the click: a click on a text cell can
        // open its editor, which would take the keys.
        ImVec2 pos;
        BULK_REQUIRE(CellCenter(ctx, DrawnKeys().front(), *rows.begin(), &pos));
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->MouseMoveToPos(pos);
        ctx->Yield();
        ctx->MouseClick(ImGuiMouseButton_Left);
        ctx->Yield(3);
        const std::uint64_t redoJob = g_ui.nextBulkJobId;
        ctx->KeyPress(ImGuiKey_Y | ImGuiMod_Ctrl);
        ctx->Yield(3);
        BULK_REQUIRE(FindJob(redoJob) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, redoJob));
        IM_CHECK_NO_RET(FieldsOf(*env.App, ids, "summary") == renamed);
        SelectRows({});
    };
}

// BulkFieldEdit/Revert_FailedJobToastTakesBackTheRowsThatSaved: a job with a failed row keeps the Undo button for the
// rows that did save, and a click on the toast's body still opens the Notification Center.
static void RegisterRevertFailedJob(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Revert_FailedJobToastTakesBackTheRowsThatSaved");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);

        const std::set<int> rows = EditableRows(3);
        SelectRows(rows);
        const std::set<std::string> ids = IdsAtRows(rows);
        const std::map<std::string, std::string> before = FieldsOf(*env.App, ids, "summary");
        SmatchetToastManager::Instance().DismissAllLive();
        env.Fake->EnqueueUpdateIssueFieldsFailure("refused by the test");
        const std::uint64_t jobId = TypeIntoBulkPopup(ctx, "Summary", 3, kSummaryKey, "Partly renamed");
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));
        const BulkSummary summary = smatchet::grid::bulk::Summarize(*FindJob(jobId));
        IM_CHECK_NO_RET(summary.Failed == 1);
        IM_CHECK_NO_RET(summary.Saved == 2);

        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        const std::uint64_t revertJob = g_ui.nextBulkJobId;
        BULK_REQUIRE(toast_ui_test::ClickNewestUndoToast(ctx, "/**/undo"));
        ctx->Yield(3);
        BULK_REQUIRE(FindJob(revertJob) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, revertJob));
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 2); // the failed row is not resent
        IM_CHECK_NO_RET(FieldsOf(*env.App, ids, "summary") == before);

        // A second failed job: a click on the body still opens the Notification Center.
        SelectRows(rows);
        SmatchetToastManager::Instance().DismissAllLive();
        env.Fake->EnqueueUpdateIssueFieldsFailure("refused by the test");
        const std::uint64_t secondJob = TypeIntoBulkPopup(ctx, "Summary", 3, kSummaryKey, "Partly renamed again");
        BULK_REQUIRE(FindJob(secondJob) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, secondJob));
        const ToastHistoryEntry* failedToast = toast_ui_test::FindToastTitled(BulkToastTitle("Summary"));
        BULK_REQUIRE(failedToast != nullptr);
        const std::function<void()> selectFailed = failedToast->RowAction;
        g_ui.showNotificationCenterWindow = false;
        BULK_REQUIRE(toast_ui_test::ClickNewestUndoToast(ctx, "/body"));
        ctx->Yield(3);
        IM_CHECK_NO_RET(g_ui.showNotificationCenterWindow);
        BULK_REQUIRE(static_cast<bool>(selectFailed));
        SelectRows({});
        ctx->Yield(2);
        selectFailed();
        ctx->Yield(3);
        IM_CHECK_NO_RET(Pane().gridState.RectSel.Rows.size() == 1);
        g_ui.showNotificationCenterWindow = false;
        SelectRows({});
    };
}

// BulkFieldEdit/Revert_DateTimeGivesEachRowItsOwnValueBack: odd fixture rows hold a start time and even rows none, so
// the revert writes some times back and clears the others.
static void RegisterRevertDateTime(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Revert_DateTimeGivesEachRowItsOwnValueBack");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        const char* const kStartKey = "field:customfield_10100";
        BULK_REQUIRE(
            RunCommand(ctx, env.App, "view.update", {{"fields", nlohmann::json::array({"customfield_10100"})}}).Ok);
        BULK_REQUIRE(StepUntil(ctx, 300, [&] { return IndexOfKey(kStartKey) >= 0; }));
        ctx->Yield(10);

        const std::set<int> rows = EditableRows(4);
        SelectRows(rows);
        const std::set<std::string> ids = IdsAtRows(rows);
        const std::map<std::string, std::string> before = FieldsOf(*env.App, ids, "customfield_10100");
        BULK_REQUIRE(OpenBulkPopup(ctx, "Start time", 4, 2, kStartKey));
        ctx->ItemClick("//$FOCUSED/##typedDate");
        ctx->KeyChars("2027-03-04");
        ctx->Yield(2);
        const std::uint64_t jobId = g_ui.nextBulkJobId;
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));
        for (const std::string& id : ids) {
            IM_CHECK_NO_RET(FieldOf(*env.App, id, "customfield_10100").rfind("2027-03-04T", 0) == 0);
        }

        // One row shows the same instant written in another zone, as a sync may return it: not a change.
        const std::string zonedId = *ids.begin();
        const std::string written = FieldOf(*env.App, zonedId, "customfield_10100");
        BULK_REQUIRE(written.find("T09:30:00.000+0000") != std::string::npos);
        const std::string zoned = "2027-03-04T10:30:00.000+0100";
        const std::shared_ptr<const TrackerField> startTime = env.App->FindFieldSnapshotById("customfield_10100");
        BULK_REQUIRE(startTime != nullptr);
        env.App->SubmitFieldEditWithBase(env.App->LatchPendingActionTargetForPane(Pane().id), zonedId, *startTime,
                                         {zoned}, written, false);
        BULK_REQUIRE(StepUntil(ctx, 300, [&] { return FieldOf(*env.App, zonedId, "customfield_10100") == zoned; }));

        SelectRows({});
        const std::uint64_t revertJob = RevertLastBulkFromMenu(ctx, kStartKey, 0, 4);
        BULK_REQUIRE(revertJob != 0);
        BULK_REQUIRE(FindJob(revertJob) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, revertJob));
        IM_CHECK_NO_RET(smatchet::grid::bulk::Summarize(*FindJob(revertJob)).Saved == 4);
        IM_CHECK_NO_RET(FieldsOf(*env.App, ids, "customfield_10100") == before);
        BULK_REQUIRE(RunCommand(ctx, env.App, "view.update", {{"fields", nlohmann::json::array({"summary"})}}).Ok);
    };
}

// BulkFieldEdit/Revert_OfflineQueuesTheOldValueAfterTheNewOne: reverting a job that is still waiting in the offline
// queue adds the old value behind it, so replaying oldest first ends at the old value.
static void RegisterRevertOffline(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Revert_OfflineQueuesTheOldValueAfterTheNewOne");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);

        const std::set<int> rows = EditableRows(3);
        SelectRows(rows);
        const std::set<std::string> ids = IdsAtRows(rows);
        const std::map<std::string, std::string> before = FieldsOf(*env.App, ids, "summary");
        const std::uint64_t jobId = g_ui.nextBulkJobId;
        BULK_REQUIRE(OpenBulkPopup(ctx, "Summary", 3, 2, kSummaryKey));
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *env.App, TrackerConnectivityState::TransportDown));
        ctx->KeyChars("Renamed offline");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));
        BULK_REQUIRE(WaitForQueuePanel(ctx, *env.App, 3));

        SelectRows({});
        const std::uint64_t revertJob = RevertLastBulkFromMenu(ctx, kSummaryKey, 0, 3);
        BULK_REQUIRE(revertJob != 0);
        BULK_REQUIRE(FindJob(revertJob) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, revertJob));
        IM_CHECK_NO_RET(smatchet::grid::bulk::Summarize(*FindJob(revertJob)).Queued == 3);

        // Per issue: the new value first, the old value behind it.
        std::map<std::string, std::vector<std::string>> queued;
        std::vector<std::int64_t> queuedRowIds;
        for (const PendingFieldEditRecord& rec : env.App->GetPendingFieldEdits()) {
            if (rec.FieldId == "summary" && ids.count(rec.IssueKey) != 0) {
                queued[rec.IssueKey].push_back(rec.FieldsPayloadJson);
                queuedRowIds.push_back(rec.Id);
            }
        }
        if (!queuedRowIds.empty()) {
            env.App->DeletePendingFieldEdits(queuedRowIds); // never leak the rows into a retry or a later test
        }
        for (const std::string& id : ids) {
            IM_CHECK_NO_RET(queued[id].size() == 2);
            if (queued[id].size() == 2) {
                IM_CHECK_NO_RET(queued[id][0].find("Renamed offline") != std::string::npos);
                IM_CHECK_NO_RET(queued[id][1].find(before.at(id)) != std::string::npos);
            }
        }
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *env.App, TrackerConnectivityState::AuthenticatedReachable));
    };
}

// The queued rows of `field` per issue, oldest first; deletes them, so none leaks into a retry or a later test.
static std::map<std::string, std::vector<PendingFieldEditRecord>> TakeQueuedEdits(AppController& app,
                                                                                  const char* field) {
    std::map<std::string, std::vector<PendingFieldEditRecord>> queued;
    std::vector<std::int64_t> rowIds;
    for (const PendingFieldEditRecord& rec : app.GetPendingFieldEdits()) {
        if (rec.FieldId == field) {
            queued[rec.IssueKey].push_back(rec);
            rowIds.push_back(rec.Id);
        }
    }
    if (!rowIds.empty()) {
        app.DeletePendingFieldEdits(rowIds);
    }
    return queued;
}

// BulkFieldEdit/Revert_QueuesBehindAQueuedEditWhileOnline: a cell with an edit still in the offline queue is not
// written directly, or the replay would put the older value back. Both revert paths: the grid's and the command's.
static void RegisterRevertBehindQueued(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Revert_QueuesBehindAQueuedEditWhileOnline");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        const std::set<int> rows = EditableRows(3);
        SelectRows(rows);
        const std::set<std::string> ids = IdsAtRows(rows);
        const std::map<std::string, std::string> before = FieldsOf(*env.App, ids, "summary");
        const std::uint64_t jobId = TypeIntoBulkPopup(ctx, "Summary", 3, kSummaryKey, "Queued rename");
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));
        SelectRows({});

        const PendingActionTarget target = env.App->LatchPendingActionTargetForPane(Pane().id);
        const std::shared_ptr<const TrackerField> summary = env.App->FindFieldSnapshotById("summary");
        BULK_REQUIRE(summary != nullptr);
        const std::string queuedId = *ids.begin();
        env.App->QueueFieldEditWithoutSending(target, queuedId, *summary, {"Queued rename"});
        BULK_REQUIRE(WaitForQueuePanel(ctx, *env.App, 1));

        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();
        const std::uint64_t revertJob = RevertLastBulkFromMenu(ctx, kSummaryKey, 0, 3);
        BULK_REQUIRE(revertJob != 0);
        BULK_REQUIRE(FindJob(revertJob) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, revertJob));
        IM_CHECK_NO_RET(smatchet::grid::bulk::Summarize(*FindJob(revertJob)).Queued == 1);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 2);
        ctx->Yield(10);

        // The command path's write (ticket.revert_bulk), on a row whose queued edit it must stay behind.
        const std::string otherId = IdAtRow(*rows.rbegin() + 1);
        env.App->QueueFieldEditWithoutSending(target, otherId, *summary, {"Still queued"});
        ctx->Yield(3);
        const std::size_t callsThen = env.Fake->UpdateIssueFieldsCallCount();
        const PendingActionSubmitResult behind =
            env.App->SubmitFieldEditWithBase(target, otherId, *summary, {"Taken back"}, "Still queued", false);
        IM_CHECK_NO_RET(behind.K == PendingActionSubmitResult::Kind::Queued);
        IM_CHECK_NO_RET(env.Fake->UpdateIssueFieldsCallCount() == callsThen);
        const PendingActionSubmitResult sent =
            env.App->SubmitFieldEditWithBase(target, *ids.rbegin(), *summary, {"Sent directly"}, "unused", false);
        IM_CHECK_NO_RET(sent.K == PendingActionSubmitResult::Kind::Sent);
        IM_CHECK_NO_RET(sent.HasAppliedDisplay && sent.AppliedDisplay == "Sent directly");
        ctx->Yield(3);

        std::map<std::string, std::vector<PendingFieldEditRecord>> queued = TakeQueuedEdits(*env.App, "summary");
        IM_CHECK_NO_RET(queued[queuedId].size() == 2);
        if (queued[queuedId].size() == 2) {
            IM_CHECK_NO_RET(queued[queuedId][1].FieldsPayloadJson.find(before.at(queuedId)) != std::string::npos);
        }
        IM_CHECK_NO_RET(queued[otherId].size() == 2);
        if (queued[otherId].size() == 2) {
            IM_CHECK_NO_RET(queued[otherId][1].OriginalValue == "Still queued");
        }
        SelectRows({});
    };
}

// BulkFieldEdit/Revert_LeavesACellWithAnUnsentNewerEdit: an edit that has not landed yet, waiting or in flight, is
// not replaced.
static void RegisterRevertSparesUnsentEdit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Revert_LeavesACellWithAnUnsentNewerEdit");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        const std::set<int> rows = EditableRows(3);
        SelectRows(rows);
        const std::set<std::string> ids = IdsAtRows(rows);
        const std::uint64_t jobId = TypeIntoBulkPopup(ctx, "Summary", 3, kSummaryKey, "Renamed then edited");
        BULK_REQUIRE(FindJob(jobId) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, jobId));
        SelectRows({});
        ctx->Yield(10);

        const smatchet::grid::undo::Entry* bulk = g_ui.gridUndo.PeekNewestBulk(Pane().id);
        BULK_REQUIRE(bulk != nullptr);
        const std::shared_ptr<const TrackerField> summary = env.App->FindFieldSnapshotById("summary");
        BULK_REQUIRE(summary != nullptr);
        const std::string editedId = *ids.begin();
        PendingFieldEdit newer;
        newer.IssueId = editedId;
        newer.Field = *summary;
        newer.Values = {"Not sent yet"};
        newer.Target = env.App->LatchPendingActionTargetForPane(Pane().id);
        // One newer edit waiting and one in flight, held only until the revert has planned: both are removed again
        // before any frame can send them.
        const std::string flyingId = *ids.rbegin();
        BULK_REQUIRE(!g_ui.hasInFlightEdit);
        g_ui.inFlightEdit = newer;
        g_ui.inFlightEdit.IssueId = flyingId;
        g_ui.hasInFlightEdit = true;
        g_ui.queuedFieldEdits.push_back(newer);
        const std::uint64_t revertJob = g_ui.nextBulkJobId;
        UndoGridEntryById(*env.App, g_ui, bulk->Id);
        g_ui.hasInFlightEdit = false;
        g_ui.inFlightEdit = PendingFieldEdit();
        for (auto it = g_ui.queuedFieldEdits.begin(); it != g_ui.queuedFieldEdits.end(); ++it) {
            if (it->BulkJobId == 0 && it->IssueId == editedId) {
                g_ui.queuedFieldEdits.erase(it);
                break;
            }
        }
        ctx->Yield(3);
        BULK_REQUIRE(FindJob(revertJob) != nullptr);
        BULK_REQUIRE(WaitJobDone(ctx, revertJob));
        IM_CHECK_NO_RET(FindJob(revertJob)->Rows.size() == 1);
        IM_CHECK_NO_RET(FieldOf(*env.App, editedId, "summary") == "Renamed then edited");
        IM_CHECK_NO_RET(FieldOf(*env.App, flyingId, "summary") == "Renamed then edited");
    };
}

// BulkFieldEdit/Revert_SinglePastedDateUndoesWithCtrlZ: a single date edit is undoable like any other.
static void RegisterRevertSingleDate(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Revert_SinglePastedDateUndoesWithCtrlZ");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        BULK_REQUIRE(
            RunCommand(ctx, env.App, "view.update", {{"fields", nlohmann::json::array({"summary", "duedate"})}}).Ok);
        BULK_REQUIRE(StepUntil(ctx, 300, [] { return IndexOfKey(kDueKey) >= 0; }));
        ctx->Yield(10);

        const int row = *EditableRows(1).begin();
        const std::string id = IdAtRow(row);
        const std::string before = FieldOf(*env.App, id, "duedate");
        ImGui::SetClipboardText("2027-05-06");
        BULK_REQUIRE(RightClickCell(ctx, kDueKey, row));
        ctx->ItemClick(
            (std::string("//$FOCUSED/") + SmatchetLocalization::T("grid.paste.menu_paste", "Paste (Ctrl+V)")).c_str());
        BULK_REQUIRE(StepUntil(ctx, 900, [&] { return FieldOf(*env.App, id, "duedate").find("2027-05-06") == 0; }));
        ctx->Yield(10);

        ImVec2 pos;
        BULK_REQUIRE(CellCenter(ctx, DrawnKeys().front(), row, &pos));
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->MouseMoveToPos(pos);
        ctx->Yield();
        ctx->MouseClick(ImGuiMouseButton_Left);
        ctx->Yield(3);
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        BULK_REQUIRE(StepUntil(ctx, 900, [&] { return FieldOf(*env.App, id, "duedate") == before; }));
        BULK_REQUIRE(RunCommand(ctx, env.App, "view.update", {{"fields", nlohmann::json::array({"summary"})}}).Ok);
        SelectRows({});
    };
}

// BulkFieldEdit/Labels_PickerOffersTheTrackersLabels: a label that no loaded ticket has is offered from the tracker's
// list for the project the rows are in, and picked with the tracker's spelling.
static void RegisterLabelsFromTracker(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Labels_PickerOffersTheTrackersLabels");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        env.Fake->SetLabelList({"Only-On-Tracker"}, /*perProject=*/true);
        const std::set<int> rows = EditableRows(3);
        SelectRows(rows);
        BULK_REQUIRE(OpenBulkPopup(ctx, "Labels", 3, *rows.begin(), kLabelsKey));
        IM_CHECK_NO_RET(g_ui.bulkEditPopupRequest.LabelProjectKeys == std::vector<std::string>{"SMAT"});
        IM_CHECK_NO_RET(StepUntil(ctx, 600, [] {
            const std::vector<std::string>& offered = g_ui.bulkEditPopupRequest.LabelSuggestions;
            return std::find(offered.begin(), offered.end(), "Only-On-Tracker") != offered.end();
        }));
        IM_CHECK_NO_RET(env.Fake->FetchLabelsKeys() == std::vector<std::string>{"SMAT"});
        PickByTyping(ctx, "only-on");
        IM_CHECK_NO_RET(g_ui.bulkEditPopupRequest.Picked == std::vector<std::string>{"Only-On-Tracker"});
        ctx->ItemClick(PickCancelRef().c_str());
        ctx->Yield(2);
        SelectRows({});
    };
}

// BulkFieldEdit/Labels_PickerShowsAFailedFetch: when the tracker's labels could not be fetched, a line above the list
// says so. Text has no item to look up, so its line is measured: the Apply button sits lower while it is there.
static void RegisterLabelsPickerFetchFailure(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "Labels_PickerShowsAFailedFetch");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        env.Fake->SetLabelList({}, /*perProject=*/false); // the site's list: no other case has asked for it
        env.Fake->SetLabelListError("no route to the labels");
        const std::set<int> rows = EditableRows(3);
        SelectRows(rows);
        BULK_REQUIRE(OpenBulkPopup(ctx, "Labels", 3, *rows.begin(), kLabelsKey));
        IM_CHECK_NO_RET(StepUntil(ctx, 600, [&env] {
            return env.App->TrackerLabelsForProject("SMAT").lastError == "no route to the labels";
        }));
        const auto applyTop = [ctx] {
            ctx->Yield(4); // the popup resizes over two frames
            const ImGuiTestItemInfo apply = ctx->ItemInfo(PickApplyRef().c_str());
            return apply.Window != nullptr ? apply.RectFull.Min.y - apply.Window->Pos.y : 0.0f;
        };
        const float withLine = applyTop();
        env.Fake->ClearLabelList(); // nothing to wait for any more: no line
        const float without = applyTop();
        IM_CHECK_NO_RET(without > 0.0f);
        IM_CHECK_NO_RET(withLine >= without + ImGui::GetTextLineHeight());
        ctx->ItemClick(PickCancelRef().c_str());
        ctx->Yield(2);
        SelectRows({});
    };
}

// BulkFieldEdit/LabelsCell_OffersTheTrackersLabels: the same list in one row's own labels cell.
static void RegisterLabelsCellFromTracker(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BulkFieldEdit", "LabelsCell_OffersTheTrackersLabels");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        Env env;
        if (!Setup(ctx, &env)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        env.Fake->SetLabelList({"Only-On-Tracker"}, /*perProject=*/true);
        SelectRows({});
        const int row = *EditableRows(1).begin();
        std::set<std::string> want = LabelsOf(*env.App, IdAtRow(row));
        want.insert("Only-On-Tracker");
        const std::size_t callsBefore = env.Fake->UpdateIssueFieldsCallCount();

        SmatchetToastManager::Instance().DismissAllLive();
        ctx->PopupCloseAll();
        ctx->Yield(2);
        ImVec2 pos;
        BULK_REQUIRE(CellCenter(ctx, kLabelsKey, row, &pos));
        ctx->MouseMoveToPos(pos);
        ctx->MouseClick(0);
        BULK_REQUIRE(StepUntil(ctx, 30, [] { return GImGui->OpenPopupStack.Size > 0; }));
        IM_CHECK_NO_RET(StepUntil(ctx, 600, [&env] {
            const LabelListLookup known = env.App->TrackerLabelsForProject("SMAT");
            return known.labels && !known.labels->empty();
        }));
        ctx->Yield(2);
        PickByTyping(ctx, "only-on");
        IM_CHECK_NO_RET(StepUntil(ctx, 600, [&] { return env.Fake->UpdateIssueFieldsCallCount() == callsBefore + 1; }));
        if (env.Fake->UpdateIssueFieldsCallCount() > callsBefore) {
            IM_CHECK_NO_RET(SentValues(env.Fake->UpdateIssueFieldsCalls()[callsBefore].Fields) == want);
        }
        ctx->PopupCloseAll();
    };
}

extern "C" void SmatchetRegisterBulkFieldEditTests(ImGuiTestEngine* engine) {
    RegisterRevertBehindQueued(engine);
    RegisterRevertSparesUnsentEdit(engine);
    RegisterRevertSingleDate(engine);
    RegisterCommandPath(engine);
    RegisterGridSearchFocusKeepsModal(engine);
    RegisterCellMenuEsc(engine);
    RegisterMenuItemVisibility(engine);
    RegisterMenuItemRange(engine);
    RegisterPickRange(engine);
    RegisterTypedValues(engine);
    RegisterTypedDurationAndDateTime(engine);
    RegisterNoClearOnRequiredType(engine);
    RegisterKeyCellCopy(engine);
    RegisterKeyCellWatch(engine);
    RegisterKeyCellWatchOtherPane(engine);
    RegisterKeyCellWatchCommitRow(engine);
    RegisterPickSavesEveryRow(engine);
    RegisterConfirmStep(engine);
    RegisterConfirmOfClear(engine);
    // After the cases that save the first rows: it leaves SMAT-12 read-only for the rest of the run.
    RegisterCellEditableAsksOwnTracker(engine);
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    RegisterLuaCellPermission(engine);
#endif
    RegisterOfflineQueues(engine);
    RegisterShutdownHandOff(engine);
    RegisterBulkRequest(engine);
    RegisterBulkRequestRules(engine);
    RegisterBulkRequestFailures(engine);
    RegisterEditNamesItsAccount(engine);
    RegisterHeldEditToast(engine);
    RegisterOpenDropdownTicks(engine);
    RegisterSaveBeforeSuspend(engine);
    RegisterEditOnItsWayBeforeSuspend(engine);
    RegisterRealWorkerBeforeSuspend(engine);
    RegisterLabelsModeToggle(engine);
    RegisterLabelsAddMode(engine);
    RegisterLabelsSecondAdd(engine);
    RegisterLabelsAddDuringBatch(engine);
    RegisterUndoRowsThatLeft(engine);
    RegisterSharedNameIsSent(engine);
    RegisterUndoToastButtonWaits(engine);
    RegisterLongTextSaveDraft(engine);
    RegisterLabelsOfTheField(engine);
    RegisterLabelsRemoveMode(engine);
    RegisterLabelsEnterKeepsModal(engine);
    RegisterLabelsEnterNothingTicked(engine);
    RegisterStatusCommonMoves(engine);
    RegisterStatusNoCommonMove(engine);
    RegisterStatusOfflineCatalog(engine);
    RegisterStatusFetchesPerGroup(engine);
    RegisterRevertFromMenu(engine);
    RegisterRevertFailedJob(engine);
    RegisterRevertDateTime(engine);
    RegisterRevertOffline(engine);
    // Last: they leave live answers cached, which the per-group case above counts fetches against.
    RegisterStatusPickerAsksRowsTracker(engine);
    RegisterStatusComboAsksRowsTracker(engine);
    RegisterLabelsFromTracker(engine);
    RegisterLabelsCellFromTracker(engine);
    RegisterLabelsPickerFetchFailure(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
