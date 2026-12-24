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
#include "CachedTicketTypes.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Config/ConfigManager.h"
#include "DraftStore.h"
#include "FakeNetworkSwitch.h"
#include "FakeTrackerClient.h"
#include "FieldEditPipelineService.h" // UnsentFieldEdits (cleared after the shutdown hand-off case)
#include "GridPane.h"
#include "SmatchetGridUiSupport.h" // ComputeGridSortSignature
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"
#include "Ui/BulkFieldEditPure.h"
#include "Ui/SmatchetToast.h"
#include "UiTestWriteScope.h"
#include "two_tracker_panes.h" // a GitHub pane beside the Jira one

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <future>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <vector>

extern UiDrawSession g_ui;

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

// The newest toast whose title is `title`, or null.
const ToastHistoryEntry* LastToastTitled(const std::string& title) {
    const std::vector<ToastHistoryEntry>& history = SmatchetToastManager::Instance().History();
    for (auto it = history.rbegin(); it != history.rend(); ++it) {
        if (it->Title == title) {
            return &*it;
        }
    }
    return nullptr;
}

std::string BulkToastTitle(const char* fieldName) {
    return SmatchetLocalization::Format("grid.bulk.done_title", "Bulk edit: %s", fieldName);
}

std::string CountText(const char* key, const char* fallback, int count) {
    return SmatchetLocalization::Format(key, fallback, count);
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
        const ToastHistoryEntry* toast = LastToastTitled(BulkToastTitle("Priority"));
        IM_CHECK_NO_RET(toast != nullptr);
        if (toast != nullptr) {
            IM_CHECK_NO_RET(toast->Message.find(CountText("grid.bulk.n_saved", "%d saved", 5)) != std::string::npos);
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

        const ToastHistoryEntry* toast = LastToastTitled(BulkToastTitle("Priority"));
        IM_CHECK_NO_RET(toast != nullptr);
        if (toast != nullptr) {
            IM_CHECK_NO_RET(toast->Message.find(CountText("grid.bulk.n_saved", "%d saved", expectedSaved)) !=
                            std::string::npos);
            IM_CHECK_NO_RET(toast->Message.find(CountText("grid.bulk.n_skipped", "%d skipped",
                                                          static_cast<int>(expectedSkipped.size()))) !=
                            std::string::npos);
            // The toast says which rows were skipped, so nobody has to open the log.
            IM_CHECK_NO_RET(toast->Message.find(SmatchetLocalization::T("grid.bulk.toast_skipped", "Skipped:")) !=
                            std::string::npos);
            for (const std::string& id : expectedSkipped) {
                IM_CHECK_NO_RET(toast->Message.find(id) != std::string::npos);
            }
        }
        // A click on the toast opens the Notification Center.
        g_ui.showNotificationCenterWindow = false;
        const std::size_t liveToasts = SmatchetToastManager::Instance().LiveCount();
        IM_CHECK_NO_RET(liveToasts >= 1);
        if (liveToasts >= 1) {
            const std::string body = "//##toast_hit_" + std::to_string(liveToasts - 1) + "/body";
            IM_CHECK_NO_RET(ctx->ItemInfo(body.c_str(), ImGuiTestOpFlags_NoError).ID != 0);
            ctx->ItemClick(body.c_str());
            ctx->Yield(3);
            IM_CHECK_NO_RET(g_ui.showNotificationCenterWindow);
            g_ui.showNotificationCenterWindow = false;
        }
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

        const ToastHistoryEntry* toast = LastToastTitled(BulkToastTitle("Priority"));
        IM_CHECK_NO_RET(toast != nullptr);
        if (toast != nullptr) {
            IM_CHECK_NO_RET(toast->Message.find(CountText("grid.bulk.n_queued", "%d queued", 3)) != std::string::npos);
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
        const ToastHistoryEntry* toast = LastToastTitled(BulkToastTitle("Labels"));
        IM_CHECK_NO_RET(toast != nullptr);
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

extern "C" void SmatchetRegisterBulkFieldEditTests(ImGuiTestEngine* engine) {
    RegisterCommandPath(engine);
    RegisterGridSearchFocusKeepsModal(engine);
    RegisterMenuItemVisibility(engine);
    RegisterMenuItemRange(engine);
    RegisterPickRange(engine);
    RegisterTypedValues(engine);
    RegisterTypedDurationAndDateTime(engine);
    RegisterKeyCellCopy(engine);
    RegisterPickSavesEveryRow(engine);
    RegisterConfirmStep(engine);
    RegisterOfflineQueues(engine);
    RegisterShutdownHandOff(engine);
    RegisterLabelsModeToggle(engine);
    RegisterLabelsAddMode(engine);
    RegisterLabelsSecondAdd(engine);
    RegisterUndoRowsThatLeft(engine);
    RegisterUndoToastButtonWaits(engine);
    RegisterLongTextSaveDraft(engine);
    RegisterLabelsRemoveMode(engine);
    RegisterLabelsEnterKeepsModal(engine);
    RegisterLabelsEnterNothingTicked(engine);
    RegisterStatusCommonMoves(engine);
    RegisterStatusNoCommonMove(engine);
    RegisterStatusOfflineCatalog(engine);
    RegisterStatusFetchesPerGroup(engine);
    // Last: they leave live answers cached, which the per-group case above counts fetches against.
    RegisterStatusPickerAsksRowsTracker(engine);
    RegisterStatusComboAsksRowsTracker(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
