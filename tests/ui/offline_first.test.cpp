// offline_first.test.cpp — bucket-E tests for Quality Pillar 6 (offline-first).
//
// Runs against the offline-first fixture (tests/fixtures/jira_backend/offline-first.json) booted via
// SMATCHET_TEST_JIRA_BACKEND_FIXTURE; scripts/dev/test-ui-offline-first.sh sets it and the
// OfflineFirst filter. The fixture's FakeTrackerClient is attached to the process-wide
// GlobalFakeNetwork() switch (tests/support/FakeNetworkSwitch.h), so a test takes the tracker offline
// by flipping that switch and every network-shaped call fails like a real outage. Each test restores
// the switch with ScopedFakeNetworkReset.
//
// Tests are APP-STATE-COUPLED (like jira_deterministic_backend.test.cpp): they call the live
// AppController through SmatchetActiveUiTestAppController() and assert on its state, not on ImGui
// labels. Under any other fixture they skip with an informational log.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "CachedTicketTypes.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Config/CacheBackendKeyPure.h"
#include "Config/ConfigManager.h"
#include "DataFreshnessCue.h"
#include "DraftStore.h" // drafts::Erase — the kept new-issue row
#include "PendingActionTypes.h"
#include "FakeNetworkSwitch.h"
#include "FakeTrackerClient.h"
#include "GridContextDepsAdapter.h"
#include "LinearAccount.h"
#include "LocalCacheManager.h"       // enqueue rows for another site directly
#include "LookupPayloadsPure.h"      // SerializeUsers — the saved roster payload
#include "SmatchetCommentsModalUi.h" // OpenCommentsModal + GetCommentsModalSnapshotForTests
#include "SmatchetGridUiSupport.h"   // ProcessGridFieldEdits — the real grid commit pipeline
#include "IconsFontAwesome6.h"       // the header's icon-only "+ New Issue" button
#include "SmatchetProjectPicker.h"   // StartAllProjectsFetch — the picker's "All projects" load
#include "ToastHistoryTestHelpers.h"
#include "SmatchetUiSession.h"               // g_ui, PendingFieldEdit
#include "Tracker/TrackerGridFieldDisplay.h" // the watchers cell + window, driven with a test-owned state
#include "Types/ConnectivityTypes.h"
#include "Types/ProjectComponentsTypes.h"
#include "Types/TransitionsTypes.h"
#include "Ui/PendingActionSubmitAsync.h"      // WaitsForSettingsText
#include "Ui/SmatchetOfflineQueueActionsUi.h" // HeldRowsDrawnForTests
#include "Ui/SmatchetToast.h"                 // SmatchetToastManager — clear live toasts before a click
#include "Ui/SmatchetUserInfoUi.h"
#include "two_tracker_panes.h"
#include "UiTestWriteScope.h" // BucketE::UiTestWriteScope — the fresh profile defaults to read-only

#include "imgui.h"
#include "imgui_internal.h" // FindWindowByName — the real-window probe
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

// True when the app was booted with the offline-first fixture; otherwise logs a SKIP.
const char* OfflineFixturePath() {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
    const char* fixture = std::getenv("SMATCHET_TEST_JIRA_BACKEND_FIXTURE");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    return fixture;
}

bool OfflineFirstFixtureActive(ImGuiTestContext* ctx) {
    const char* fixture = OfflineFixturePath();
    if (fixture != nullptr && std::strstr(fixture, "offline-first") != nullptr) {
        return true;
    }
    ctx->LogInfo("SKIP: offline-first fixture not active");
    return false;
}

// offline-first-empty.json: the same tracker with no issues.
bool EmptyOfflineFixture() {
    const char* fixture = OfflineFixturePath();
    return fixture != nullptr && std::strstr(fixture, "offline-first-empty") != nullptr;
}

// Yield one frame at a time until `done()` holds or `maxFrames` pass; returns the final `done()`.
template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, int maxFrames, Pred done) {
    for (int i = 0; i < maxFrames && !done(); ++i) {
        ctx->Yield();
    }
    return done();
}

// Pull the connectivity probe forward every frame until the app reports `want` (the probe interval
// would otherwise make the test wait for the next scheduled probe).
bool WaitForConnectivity(ImGuiTestContext* ctx, AppController& app, TrackerConnectivityState want) {
    return YieldUntil(ctx, 600, [&app, want]() {
        if (app.GetLastTrackerConnectivityState() == want) {
            return true;
        }
        app.RequestTrackerProbeNow();
        return false;
    });
}

// The queued offline edit for (issueKey, fieldId), or null when none is queued.
const PendingFieldEditRecord* FindQueuedEdit(const std::vector<PendingFieldEditRecord>& rows, const char* issueKey,
                                             const char* fieldId) {
    const auto it = std::find_if(rows.begin(), rows.end(), [issueKey, fieldId](const PendingFieldEditRecord& r) {
        return r.IssueKey == issueKey && r.FieldId == fieldId;
    });
    return it == rows.end() ? nullptr : &*it;
}

// The structured comment thread saved with the in-memory ticket, or "" when there is none.
std::string SavedCommentThread(const AppController& app, const char* issueId) {
    const auto tickets = app.GetActiveTicketsSnapshot();
    if (!tickets) {
        return std::string();
    }
    const auto it = std::find_if(tickets->begin(), tickets->end(),
                                 [issueId](const CachedTicket& ticket) { return ticket.id == issueId; });
    return it == tickets->end() ? std::string() : it->GetFieldRichValue(kCommentThreadRichKey);
}

// The primary grid pane's live ticket table (its scrolling child is named "<window>/TicketGrid_<id>"), or null.
const ImGuiTable* LiveTicketGridTable() {
    ImGuiContext& g = *GImGui;
    for (int n = 0; n < g.Tables.GetMapSize(); ++n) {
        const ImGuiTable* table = g.Tables.TryGetMapData(n);
        if (table != nullptr && table->InnerWindow != nullptr && table->LastFrameActive >= g.FrameCount - 1 &&
            std::strstr(table->InnerWindow->Name, "/TicketGrid_") != nullptr) {
            return table;
        }
    }
    return nullptr;
}

// Wait until the comments modal's load has ended (FetchInFlight released).
bool WaitForCommentsLoad(ImGuiTestContext* ctx) {
    return YieldUntil(ctx, 300, []() {
        const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
        return snap.Active && !snap.FetchInFlight;
    });
}

// Close the comments modal the way a user does (Esc with an empty draft). Not asserted: the modal
// only renders from a focused grid pane, and the next OpenCommentsModal resets its state anyway.
void CloseCommentsModalWithEscape(ImGuiTestContext* ctx) {
    ctx->KeyPress(ImGuiKey_Escape);
    if (!YieldUntil(ctx, 30, []() { return !GetCommentsModalSnapshotForTests().Active; })) {
        ctx->LogWarning("comments modal still open after Esc (grid pane not focused?)");
    }
}

TransitionsQuery MakeTransitionsQuery(const char* issueId, const char* issueType) {
    TransitionsQuery q;
    q.IssueId = issueId;
    q.ProjectKey = "OFF";
    q.IssueTypeKey = issueType;
    q.FromStatusKey = "1"; // in the fixture catalog
    q.FromStatusName = "To Do";
    return q;
}

} // namespace

// OfflineFirst/Catalog_SurvivesTransportDown: a field-catalog refresh that fails because the tracker
// is unreachable keeps the catalog the user already has, raises no catalog error and shows a Warning
// (not Error) banner.
static void RegisterOfflineFirstCatalogSurvivesTransportDown(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Catalog_SurvivesTransportDown");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr); // surfaces as a test failure with context
            return;
        }
        const TrackerConfig cfg = ConfigManager::Load();

        // Online: the fixture's scripted catalog loads.
        IM_CHECK_NO_RET(app->RefreshFieldCatalog(cfg));
        IM_CHECK_NO_RET(!app->GetAvailableFields()->empty());
        IM_CHECK_NO_RET(app->GetFieldCatalogError().empty());

        // Offline: the refresh fails at the transport level...
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(!app->RefreshFieldCatalog(cfg));
        IM_CHECK_NO_RET(smatchet_tests::GlobalFakeNetwork().CallsWhileDown() >= 1);

        // ...but the catalog the user already had survives, with a warning rather than an error.
        IM_CHECK_NO_RET(!app->GetAvailableFields()->empty());
        IM_CHECK_NO_RET(app->GetFieldCatalogError().empty());
        IM_CHECK_NO_RET(app->GetTrackerConnectivityBannerForUi(nullptr).Kind ==
                        TrackerConnectivityBannerForUi::Level::Warning);
    };
}

// OfflineFirst/StatusCombo_OfflineShowsOptions: the status combo's transitions lookup never needs the
// network once a workflow edge was seen. Online, OFF-1's live transitions load (Fresh) and are
// remembered for (OFF, bug, To Do); offline, OFF-2 with the same project, type and status gets the
// remembered targets without any network call, and an unseen edge yields no options (the combo then
// lists every catalog status, covered by StatusComboOptionsPure). Drives the service through the app
// API, so no ImGui cell ids are needed.
static void RegisterOfflineFirstStatusComboOfflineShowsOptions(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "StatusCombo_OfflineShowsOptions");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }
        using smatchet::offline::DataFreshness;
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));

        // Online: the live transitions load in the background and are remembered.
        const TransitionsQuery online = MakeTransitionsQuery("OFF-1", "bug");
        app->EnsureIssueTransitionsLoaded(online, app->LatchPendingActionTarget());
        IM_CHECK_NO_RET(YieldUntil(ctx, 300, [app, &online]() {
            return app->GetAvailableTransitionsForIssue(online, app->LatchPendingActionTarget()).freshness ==
                   DataFreshness::Fresh;
        }));
        const TransitionsLookup live = app->GetAvailableTransitionsForIssue(online, app->LatchPendingActionTarget());
        IM_CHECK_NO_RET(live.applicable);
        IM_CHECK_NO_RET(live.options.size() == 2);
        // Saved for offline use once a second read has confirmed the status they start from (#3017).
        const TransitionsQuery sameEdge = MakeTransitionsQuery("OFF-2", "bug");
        IM_CHECK_NO_RET(YieldUntil(ctx, 300, [app, &sameEdge]() {
            return app->GetAvailableTransitionsForIssue(sameEdge, app->LatchPendingActionTarget()).fromLearned;
        }));

        // Offline: wait until the app knows it, then look up an issue that was never fetched.
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::TransportDown));
        smatchet_tests::GlobalFakeNetwork().ResetCounters();

        app->EnsureIssueTransitionsLoaded(sameEdge, app->LatchPendingActionTarget());
        const TransitionsQuery unseenEdge = MakeTransitionsQuery("OFF-9", "task");
        app->EnsureIssueTransitionsLoaded(unseenEdge, app->LatchPendingActionTarget());
        ctx->Yield(10);

        const TransitionsLookup learned =
            app->GetAvailableTransitionsForIssue(sameEdge, app->LatchPendingActionTarget());
        IM_CHECK_NO_RET(learned.applicable);
        IM_CHECK_NO_RET(learned.fromLearned);
        IM_CHECK_NO_RET(learned.options.size() == 2);
        IM_CHECK_NO_RET(learned.freshness == DataFreshness::CachedOffline);

        const TransitionsLookup unseen =
            app->GetAvailableTransitionsForIssue(unseenEdge, app->LatchPendingActionTarget());
        IM_CHECK_NO_RET(unseen.applicable);
        IM_CHECK_NO_RET(unseen.options.empty());

        IM_CHECK_NO_RET(smatchet_tests::GlobalFakeNetwork().CallsWhileDown() == 0);

        // Leave the app online for the next test.
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
    };
}

// OfflineFirst/StatusEdit_OfflineQueuesThenReplays: a status change made through the real grid commit
// pipeline while the tracker is unreachable is saved to the offline queue at once, with no network
// request, and is sent exactly once after the connection returns. Drives ProcessGridFieldEdits (as
// the debug.grid.edit-burst command does), so no ImGui cell ids are needed.
static void RegisterOfflineFirstStatusEditOfflineQueuesThenReplays(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "StatusEdit_OfflineQueuesThenReplays");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        BucketE::UiTestWriteScope writeScope; // the queue write must land: a rejected write would pass vacuously
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }
        const std::shared_ptr<ITrackerBackend> backend = app->BackendShared();
        auto* fake = dynamic_cast<smatchet_tests::FakeTrackerClient*>(backend.get());
        // Copied at once, so the test owns the field it edits whatever a later field-catalog fetch (the yields
        // below) does to the catalog.
        const std::shared_ptr<const TrackerField> foundStatusField = app->FindFieldSnapshotById("status");
        const auto tickets = app->GetActiveTicketsSnapshot();
        IM_CHECK_NO_RET(fake != nullptr);
        IM_CHECK_NO_RET(foundStatusField != nullptr);
        IM_CHECK_NO_RET(tickets != nullptr);
        if (!fake || !foundStatusField || !tickets) {
            return;
        }
        const TrackerField statusField = *foundStatusField;
        const auto ticketIt = std::find_if(tickets->begin(), tickets->end(),
                                           [](const CachedTicket& ticket) { return ticket.id == "OFF-1"; });
        IM_CHECK_NO_RET(ticketIt != tickets->end());
        IM_CHECK_NO_RET(FindQueuedEdit(app->GetPendingFieldEdits(), "OFF-1", "status") == nullptr);
        if (ticketIt == tickets->end()) {
            return;
        }

        // Offline, and the app knows it.
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::TransportDown));
        smatchet_tests::GlobalFakeNetwork().ResetCounters();
        const std::size_t updatesBefore = fake->UpdateIssueFieldsCallCount();

        // "To Do" -> "In Progress" (option id "2"), with the scalar base the grid captures.
        PendingFieldEdit edit;
        edit.IssueId = "OFF-1";
        edit.Field = statusField;
        edit.Values = {"2"};
        edit.OriginalValue = ticketIt->GetFieldValue("status");
        edit.HasOriginalValue = true;
        ProcessGridFieldEdits(*app, g_ui, {edit}, false);

        // Queued straight away, without trying the network first.
        IM_CHECK_NO_RET(YieldUntil(
            ctx, 120, [app]() { return FindQueuedEdit(app->GetPendingFieldEdits(), "OFF-1", "status") != nullptr; }));
        IM_CHECK_NO_RET(smatchet_tests::GlobalFakeNetwork().CallsWhileDown() == 0);

        // Back online: the recovery restarts the replay timers and the queued edit is sent once.
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        const bool drained = YieldUntil(
            ctx, 900, [app]() { return FindQueuedEdit(app->GetPendingFieldEdits(), "OFF-1", "status") == nullptr; });
        if (!drained) {
            const std::vector<PendingFieldEditRecord> rows = app->GetPendingFieldEdits();
            const PendingFieldEditRecord* row = FindQueuedEdit(rows, "OFF-1", "status");
            ctx->LogError("queued status edit did not replay: connectivity=%d read_only=%d backend_key='%s' "
                          "attempts=%d conflict=%d last_error='%s'",
                          static_cast<int>(app->GetLastTrackerConnectivityState()),
                          ConfigManager::Load().ReadOnlyMode ? 1 : 0, row ? row->BackendKey.c_str() : "",
                          row ? row->Attempts : -1, row && row->HasMergeConflict ? 1 : 0,
                          row ? row->LastError.c_str() : "");
            if (row) {
                app->DeletePendingFieldEdits({row->Id}); // never leak the row into a retry or a later test
            }
        }
        IM_CHECK_NO_RET(drained);
        IM_CHECK_NO_RET(app->GetDeadPendingFieldEdits().empty());
        // The row is deleted only after UpdateIssueFields returned, so this read sees the call.
        IM_CHECK_NO_RET(fake->UpdateIssueFieldsCallCount() == updatesBefore + 1);
        if (fake->UpdateIssueFieldsCallCount() > updatesBefore) {
            // The fake's BuildFieldPayload encodes the edit as {"values": [...]}: the replay must send "2".
            const smatchet_tests::UpdateIssueFieldsCall& call = fake->UpdateIssueFieldsCalls().back();
            IM_CHECK_NO_RET(call.IssueId == "OFF-1");
            IM_CHECK_NO_RET(call.Fields.is_object() && call.Fields.contains("values"));
            IM_CHECK_NO_RET(call.Fields.value("values", nlohmann::json::array()) == nlohmann::json::array({"2"}));
        }
    };
}

// OfflineFirst/RawHtmlEdit_IsSentAsHtml (#3314): a description edited in raw mode goes out marked as HTML even when it
// starts with text, both in the offline queue and in the replay of it.
static void RegisterOfflineFirstRawHtmlEditIsSentAsHtml(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "RawHtmlEdit_IsSentAsHtml");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        BucketE::UiTestWriteScope writeScope;
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK_NO_RET(app != nullptr);
        const std::shared_ptr<ITrackerBackend> backend = app ? app->BackendShared() : nullptr;
        auto* fake = dynamic_cast<smatchet_tests::FakeTrackerClient*>(backend.get());
        IM_CHECK_NO_RET(fake != nullptr);
        if (!fake) {
            return;
        }
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::TransportDown));
        const std::size_t updatesBefore = fake->UpdateIssueFieldsCallCount();

        TrackerField description;
        description.Id = "description";
        description.Name = "Description";
        description.Type = "string";
        description.Family = TrackerFieldFamily::Text; // the offline queue takes known families only
        PendingFieldEdit edit;
        edit.IssueId = "OFF-1";
        edit.Field = description;
        edit.Values = {"Note: <b>a</b>"};
        edit.Preformatted = true;
        edit.OriginalValue = "";
        edit.HasOriginalValue = true;
        g_ui.gridEditError.clear();
        ProcessGridFieldEdits(*app, g_ui, {edit}, false);

        // The fake's BuildFieldPayload encodes the edit as {"values": [...]}.
        const nlohmann::json expected = nlohmann::json::array({"<div>Note: <b>a</b></div>"});
        const bool queued = YieldUntil(ctx, 120, [app]() {
            return FindQueuedEdit(app->GetPendingFieldEdits(), "OFF-1", "description") != nullptr;
        });
        if (!queued) {
            ctx->LogError("the edit was not queued: in_flight=%d error='%s'", g_ui.hasInFlightEdit ? 1 : 0,
                          g_ui.gridEditError.c_str());
        }
        IM_CHECK_NO_RET(queued);
        const std::vector<PendingFieldEditRecord> rows = app->GetPendingFieldEdits();
        const PendingFieldEditRecord* row = FindQueuedEdit(rows, "OFF-1", "description");
        if (row) {
            nlohmann::json payload;
            payload["values"] = expected;
            IM_CHECK_STR_EQ_NO_RET(row->FieldsPayloadJson.c_str(), payload.dump().c_str());
        }

        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        const bool drained = YieldUntil(ctx, 900, [app]() {
            return FindQueuedEdit(app->GetPendingFieldEdits(), "OFF-1", "description") == nullptr;
        });
        IM_CHECK_NO_RET(drained);
        if (!drained && row) {
            app->DeletePendingFieldEdits({row->Id}); // never leak the row into a retry or a later test
        }
        IM_CHECK_NO_RET(fake->UpdateIssueFieldsCallCount() == updatesBefore + 1);
        if (fake->UpdateIssueFieldsCallCount() > updatesBefore) {
            IM_CHECK_NO_RET(fake->UpdateIssueFieldsCalls().back().Fields.value("values", nlohmann::json()) == expected);
        }
    };
}

// OfflineFirst/Comments_OfflineShowsCachedThread: the thread a sync or an online modal fetch saved
// with the ticket is what the comments modal shows offline — at once, marked as saved data, with no
// request made (it used to sit on "Loading comments..." and then say "No comments yet.").
static void RegisterOfflineFirstCommentsOfflineShowsCachedThread(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_OfflineShowsCachedThread");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }
        const std::shared_ptr<ITrackerBackend> backend = app->BackendShared();
        auto* fake = dynamic_cast<smatchet_tests::FakeTrackerClient*>(backend.get());
        IM_CHECK_NO_RET(fake != nullptr);
        if (!fake) {
            return;
        }

        // Online: the modal loads the live thread, which is saved with the ticket.
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        OpenCommentsModal(*app, "OFF-1");
        IM_CHECK_NO_RET(WaitForCommentsLoad(ctx));
        const CommentsModalSnapshot online = GetCommentsModalSnapshotForTests();
        IM_CHECK_NO_RET(!online.FetchFailed);
        IM_CHECK_NO_RET(!online.Seeded);
        IM_CHECK_NO_RET(online.CommentCount == 1);
        IM_CHECK_NO_RET(online.FirstAuthor == "Ana Offline");
        IM_CHECK_NO_RET(SavedCommentThread(*app, "OFF-1").find("Ana Offline") != std::string::npos);
        CloseCommentsModalWithEscape(ctx);

        // Offline: the saved thread shows straight away and nothing goes to the network.
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::TransportDown));
        smatchet_tests::GlobalFakeNetwork().ResetCounters();
        const std::size_t fetchesBefore = fake->FetchIssueCommentsCalls();
        OpenCommentsModal(*app, "OFF-1");
        IM_CHECK_NO_RET(WaitForCommentsLoad(ctx));
        const CommentsModalSnapshot offline = GetCommentsModalSnapshotForTests();
        IM_CHECK_NO_RET(offline.Active);
        IM_CHECK_NO_RET(offline.Seeded);
        IM_CHECK_NO_RET(!offline.SeedPartial); // the structured thread, not the tooltip summary
        IM_CHECK_NO_RET(offline.FetchFailed);  // the load skipped the network
        IM_CHECK_NO_RET(offline.CommentCount == 1);
        IM_CHECK_NO_RET(offline.FirstAuthor == "Ana Offline");
        IM_CHECK_NO_RET(fake->FetchIssueCommentsCalls() == fetchesBefore);
        IM_CHECK_NO_RET(smatchet_tests::GlobalFakeNetwork().CallsWhileDown() == 0);
        CloseCommentsModalWithEscape(ctx);

        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
    };
}

// OfflineFirst/Comments_PostedOfflineReplays: a comment posted while the tracker is unreachable is
// saved to the pending-action queue with no request, listed in the comments modal as waiting to sync,
// and posted exactly once after reconnecting.
static void RegisterOfflineFirstCommentsPostedOfflineReplays(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_PostedOfflineReplays");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        BucketE::UiTestWriteScope writeScope; // the queue write must land: a rejected write would pass vacuously
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }
        const std::shared_ptr<ITrackerBackend> backend = app->BackendShared();
        auto* fake = dynamic_cast<smatchet_tests::FakeTrackerClient*>(backend.get());
        IM_CHECK_NO_RET(fake != nullptr);
        IM_CHECK_NO_RET(app->GetPendingActionsSnapshot()->Pending.empty());
        if (!fake) {
            return;
        }

        // Offline: posting saves the comment and sends nothing.
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::TransportDown));
        smatchet_tests::GlobalFakeNetwork().ResetCounters();
        const std::size_t postsBefore = fake->AddCommentCalls().size();
        const PendingActionSubmitResult queued =
            app->SubmitOrQueueComment(app->LatchPendingActionTarget(), "OFF-1", "offline hello");
        IM_CHECK_NO_RET(queued.K == PendingActionSubmitResult::Kind::Queued);
        IM_CHECK_NO_RET(app->GetPendingActionsSnapshot()->Pending.size() == 1);
        IM_CHECK_NO_RET(fake->AddCommentCalls().size() == postsBefore);
        IM_CHECK_NO_RET(smatchet_tests::GlobalFakeNetwork().CallsWhileDown() == 0);

        // The comments modal lists it as waiting to sync.
        OpenCommentsModal(*app, "OFF-1");
        IM_CHECK_NO_RET(GetCommentsModalSnapshotForTests().PendingCommentCount == 1);
        IM_CHECK_NO_RET(WaitForCommentsLoad(ctx));

        // Back online: the queue drains and the comment is posted exactly once.
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        app->RetryOfflineQueuesNow();
        const bool drained =
            YieldUntil(ctx, 600, [app]() { return app->GetPendingActionsSnapshot()->Pending.empty(); });
        if (!drained) {
            const auto snap = app->GetPendingActionsSnapshot();
            const PendingActionRecord* row = snap->Pending.empty() ? nullptr : &snap->Pending.front();
            ctx->LogError("queued comment did not replay: connectivity=%d state='%s' attempts=%d last_error='%s'",
                          static_cast<int>(app->GetLastTrackerConnectivityState()), row ? row->State.c_str() : "",
                          row ? row->Attempts : -1, row ? row->LastError.c_str() : "");
            if (row) {
                app->DiscardPendingActions({row->Id}); // never leak the row into a retry or a later test
            }
        }
        IM_CHECK_NO_RET(drained);
        IM_CHECK_NO_RET(app->GetPendingActionsSnapshot()->Dead.empty());
        IM_CHECK_NO_RET(fake->AddCommentCalls().size() == postsBefore + 1);
        if (fake->AddCommentCalls().size() > postsBefore) {
            IM_CHECK_NO_RET(fake->AddCommentCalls().back().IssueKey == "OFF-1");
            IM_CHECK_NO_RET(fake->AddCommentCalls().back().Body == "offline hello");
        }
        CloseCommentsModalWithEscape(ctx);
    };
}

// OfflineFirst/Comments_OfUnfocusedPaneReplay (#3303): a comment queued in one pane is posted while a pane on another
// tracker has the focus.
static void RegisterOfflineFirstCommentsOfUnfocusedPaneReplay(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Comments_OfUnfocusedPaneReplay");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope; // the queue write must land: a rejected write would pass vacuously
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }
        const std::shared_ptr<ITrackerBackend> backend = app->BackendShared();
        auto* const jira = dynamic_cast<smatchet_tests::FakeTrackerClient*>(backend.get());
        IM_CHECK_NO_RET(jira != nullptr);
        IM_CHECK_NO_RET(app->GetPendingActionsSnapshot()->Pending.empty());
        if (!jira) {
            return;
        }
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        PendingActionTarget jiraPane = app->LatchPendingActionTarget();
        two_tracker::GitHubPane gitHub;
        const bool opened = gitHub.Open(ctx, *app);
        IM_CHECK_NO_RET(opened);
        if (opened) {
            const std::size_t postsBefore = jira->AddCommentCalls().size();
            jiraPane.Connectivity = TrackerConnectivityState::TransportDown; // so the comment is queued, not sent
            const PendingActionSubmitResult queued =
                app->SubmitOrQueueComment(jiraPane, "OFF-1", "from the other pane");
            IM_CHECK_NO_RET(queued.K == PendingActionSubmitResult::Kind::Queued);
            app->RetryOfflineQueuesNow();
            const bool drained =
                YieldUntil(ctx, 600, [app]() { return app->GetPendingActionsSnapshot()->Pending.empty(); });
            IM_CHECK_NO_RET(drained);
            IM_CHECK_NO_RET(g_ui.focusedPaneId == gitHub.Id());
            IM_CHECK_NO_RET(jira->AddCommentCalls().size() == postsBefore + 1);
            IM_CHECK_NO_RET(gitHub.Client()->AddCommentCalls().empty());
            if (!drained && queued.QueueId > 0) {
                app->DiscardPendingActions({queued.QueueId}); // never leak the row into a retry or a later test
            }
        }
        IM_CHECK_NO_RET(gitHub.Close(ctx, *app));
    };
}

// OfflineFirst/Worklog_OfflineQueues: a worklog and a watch made while the tracker is unreachable are
// saved to the pending-action queue with no request, and each reaches the tracker exactly once after
// reconnecting.
static void RegisterOfflineFirstWorklogOfflineQueues(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Worklog_OfflineQueues");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        BucketE::UiTestWriteScope writeScope; // the queue write must land: a rejected write would pass vacuously
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }
        const std::shared_ptr<ITrackerBackend> backend = app->BackendShared();
        auto* fake = dynamic_cast<smatchet_tests::FakeTrackerClient*>(backend.get());
        IM_CHECK_NO_RET(fake != nullptr);
        IM_CHECK_NO_RET(app->GetPendingActionsSnapshot()->Pending.empty());
        if (!fake) {
            return;
        }

        // Offline: both are saved and nothing is sent.
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::TransportDown));
        smatchet_tests::GlobalFakeNetwork().ResetCounters();
        const std::size_t worklogsBefore = fake->AddWorklogCalls().size();
        const std::size_t watchesBefore = fake->AddWatcherCalls().size();
        const PendingActionSubmitResult worklog =
            app->SubmitOrQueueWorklog(app->LatchPendingActionTarget(), "OFF-1", "30m", "", "auto", "offline work",
                                      "2026-09-27T10:00:00.000+0000");
        IM_CHECK_NO_RET(worklog.K == PendingActionSubmitResult::Kind::Queued);
        const PendingActionSubmitResult watch = app->SubmitOrQueueWatch(app->LatchPendingActionTarget(), "OFF-1");
        IM_CHECK_NO_RET(watch.K == PendingActionSubmitResult::Kind::Queued);
        IM_CHECK_NO_RET(app->GetPendingActionsSnapshot()->Pending.size() == 2);
        // The grid's Watch button reads this: it hides while the queued watch waits, whichever session queued it.
        IM_CHECK_NO_RET(app->FindQueuedPendingActionId(PendingActionKind::WatchAdd, "OFF-1") == watch.QueueId);
        IM_CHECK_NO_RET(app->FindQueuedPendingActionId(PendingActionKind::WatchAdd, "OFF-2") == 0);
        IM_CHECK_NO_RET(fake->AddWorklogCalls().size() == worklogsBefore);
        IM_CHECK_NO_RET(fake->AddWatcherCalls().size() == watchesBefore);
        IM_CHECK_NO_RET(smatchet_tests::GlobalFakeNetwork().CallsWhileDown() == 0);

        // Back online: the queue drains and each reaches the tracker exactly once.
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        app->RetryOfflineQueuesNow();
        const bool drained =
            YieldUntil(ctx, 600, [app]() { return app->GetPendingActionsSnapshot()->Pending.empty(); });
        if (!drained) {
            const auto snap = app->GetPendingActionsSnapshot();
            for (const PendingActionRecord& row : snap->Pending) {
                ctx->LogError("queued %s did not replay: state='%s' attempts=%d last_error='%s'", row.Kind.c_str(),
                              row.State.c_str(), row.Attempts, row.LastError.c_str());
            }
            std::vector<std::int64_t> ids;
            for (const PendingActionRecord& row : snap->Pending) {
                ids.push_back(row.Id);
            }
            app->DiscardPendingActions(ids); // never leak the rows into a retry or a later test
        }
        IM_CHECK_NO_RET(drained);
        IM_CHECK_NO_RET(app->GetPendingActionsSnapshot()->Dead.empty());
        IM_CHECK_NO_RET(app->FindQueuedPendingActionId(PendingActionKind::WatchAdd, "OFF-1") == 0);
        IM_CHECK_NO_RET(fake->AddWorklogCalls().size() == worklogsBefore + 1);
        if (fake->AddWorklogCalls().size() > worklogsBefore) {
            IM_CHECK_NO_RET(fake->AddWorklogCalls().back().IssueKey == "OFF-1");
            IM_CHECK_NO_RET(fake->AddWorklogCalls().back().TimeSpent == "30m");
            IM_CHECK_NO_RET(fake->AddWorklogCalls().back().Description == "offline work");
        }
        IM_CHECK_NO_RET(fake->AddWatcherCalls().size() == watchesBefore + 1);
        if (fake->AddWatcherCalls().size() > watchesBefore) {
            IM_CHECK_NO_RET(fake->AddWatcherCalls().back() == "OFF-1");
        }
    };
}

namespace {

bool HasOption(const ProjectComponentsLookup& lookup, const char* value) {
    return lookup.options != nullptr &&
           std::any_of(lookup.options->begin(), lookup.options->end(),
                       [value](const TrackerFieldOption& option) { return option.Value == value; });
}

bool HasUser(const AppController& app, const char* accountId, const char* displayName) {
    const std::vector<TrackerUser>& users = app.GetAvailableUsers();
    return std::any_of(users.begin(), users.end(), [accountId, displayName](const TrackerUser& user) {
        return user.AccountId == accountId && user.DisplayName == displayName;
    });
}

} // namespace

// OfflineFirst/Components_OfflineShowsSavedOptions: a project's component options, once fetched, stay on
// offer while the tracker is unreachable, with no request made, and a project with nothing saved says
// "not available yet" instead of spinning on "Loading components…" (the old editor spun forever). The
// next-session restore from the lookup cache is pinned in ProjectComponentsCacheService.test.cpp.
static void RegisterOfflineFirstComponentsOfflineShowsSavedOptions(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Components_OfflineShowsSavedOptions");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }
        using smatchet::offline::DataFreshness;

        // Online: the fixture's OFF components load (the post-sync warm may already have them).
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        IM_CHECK_NO_RET(YieldUntil(ctx, 300, [app]() {
            app->EnsureProjectComponentsLoaded("OFF");
            return app->GetComponentOptionsForProject("OFF").freshness == DataFreshness::Fresh;
        }));

        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::TransportDown));
        smatchet_tests::GlobalFakeNetwork().ResetCounters();
        // What the grid does every frame for a components cell in each project.
        for (int frame = 0; frame < 10; ++frame) {
            app->EnsureProjectComponentsLoaded("OFF");
            app->EnsureProjectComponentsLoaded("NOPE");
            ctx->Yield();
        }

        const ProjectComponentsLookup off = app->GetComponentOptionsForProject("OFF");
        IM_CHECK_NO_RET(HasOption(off, "Backend"));
        IM_CHECK_NO_RET(HasOption(off, "Frontend"));
        const ProjectComponentsLookup none = app->GetComponentOptionsForProject("NOPE");
        IM_CHECK_NO_RET(none.options == nullptr);
        IM_CHECK_NO_RET(!none.inFlight);
        IM_CHECK_NO_RET(none.freshness == DataFreshness::UnavailableNoCache);
        IM_CHECK_NO_RET(std::strstr(DataFreshnessCue::CueText(none.freshness), "Loading") == nullptr);
        IM_CHECK_NO_RET(smatchet_tests::GlobalFakeNetwork().CallsWhileDown() == 0);
    };
}

// OfflineFirst/Users_RestoredFromSavedRoster: the user roster a live catalog fetch brought is saved to
// the local lookup cache (real SQLite), and a pane with no users gets it back from there while the
// tracker is unreachable, with no request made (the JQL autocomplete and assignee names used to go
// empty offline).
static void RegisterOfflineFirstUsersRestoredFromSavedRoster(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Users_RestoredFromSavedRoster");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }

        // Online: a live catalog fetch through the grid path brings (and saves) the fixture roster.
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        IM_CHECK_NO_RET(YieldUntil(ctx, 300, []() { return !g_ui.fieldCatalogLoading; }));
        g_ui.triggerCatalogRefetch = true;
        IM_CHECK_NO_RET(YieldUntil(ctx, 600, [app]() {
            return !g_ui.triggerCatalogRefetch && !g_ui.fieldCatalogLoading && HasUser(*app, "acc-ana", "Ana Offline");
        }));

        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::TransportDown));
        smatchet_tests::GlobalFakeNetwork().ResetCounters();

        // The pane loses its in-memory roster (as a tracker switch does); the saved copy comes back.
        // The save runs on a worker, so keep asking until the row is readable.
        app->SetAvailableUsers({});
        int frame = 0;
        const bool restored = YieldUntil(ctx, 600, [app, &frame]() {
            if (frame++ % 10 == 0) {
                app->SeedAvailableUsersFromStoreAsync();
            }
            return HasUser(*app, "acc-ana", "Ana Offline");
        });
        IM_CHECK_NO_RET(restored);
        IM_CHECK_NO_RET(HasUser(*app, "acc-bob", "Bob Offline"));
        IM_CHECK_NO_RET(smatchet_tests::GlobalFakeNetwork().CallsWhileDown() == 0);
    };
}

// OfflineFirst/UsersRoster_SavesInOrder: rosters saved back to back leave the NEWEST in the local lookup cache,
// never an older one written after it (the roster saves run latest-wins on their own queue, off the UI thread).
// The last roster is the fixture's own, so the saved row stays valid for the tests that restore it.
static void RegisterOfflineFirstUsersRosterSavesInOrder(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "UsersRoster_SavesInOrder");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        const std::string backendKey = app->FocusedCacheBackendKey();
        IM_CHECK_NO_RET(!backendKey.empty());

        const auto roster = [](const char* accountId, const char* displayName) {
            TrackerUser user;
            user.AccountId = accountId;
            user.DisplayName = displayName;
            return std::vector<TrackerUser>{user};
        };
        constexpr int kStaleRosters = 20;
        for (int i = 0; i < kStaleRosters; ++i) {
            const std::string id = "acc-stale-" + std::to_string(i);
            app->SaveAvailableUsersForOfflineAsync(
                backendKey, smatchet::lookup::SerializeUsers(roster(id.c_str(), "Stale Roster")));
        }
        std::vector<TrackerUser> newest = roster("acc-ana", "Ana Offline");
        TrackerUser bob;
        bob.AccountId = "acc-bob";
        bob.DisplayName = "Bob Offline";
        newest.push_back(bob);
        app->SaveAvailableUsersForOfflineAsync(backendKey, smatchet::lookup::SerializeUsers(newest));

        IM_CHECK_NO_RET(app->FlushUsersRosterSaves(std::chrono::seconds(10)));

        // The stored row itself is the newest roster, read straight from the lookup cache (a live fetch cannot
        // stand in for it).
        const std::shared_ptr<ILookupCache> store = app->LookupCacheShared();
        if (!store) {
            IM_CHECK_NO_RET(store != nullptr);
            return;
        }
        LookupCacheRow row;
        std::vector<TrackerUser> stored;
        const bool readable =
            store->TryGetLookup(backendKey, smatchet::lookup::kUsersKind, smatchet::lookup::kUsersKey, row) &&
            smatchet::lookup::ParseUsers(row.PayloadJson, stored);
        if (!readable || stored.size() != 2U) {
            IM_CHECK_NO_RET(readable && stored.size() == 2U); // the newest roster (ana, bob) is what is stored
            return;
        }
        IM_CHECK_NO_RET(stored[0].AccountId == "acc-ana" && stored[1].AccountId == "acc-bob");

        // The pane loses its in-memory roster; what the store restores is the newest save.
        app->SetAvailableUsers({});
        int frame = 0;
        const bool restored = YieldUntil(ctx, 600, [app, &frame]() {
            if (frame++ % 10 == 0) {
                app->SeedAvailableUsersFromStoreAsync();
            }
            return HasUser(*app, "acc-ana", "Ana Offline");
        });
        IM_CHECK_NO_RET(restored);
        IM_CHECK_NO_RET(HasUser(*app, "acc-bob", "Bob Offline"));
        for (int i = 0; i < kStaleRosters; ++i) {
            const std::string id = "acc-stale-" + std::to_string(i);
            IM_CHECK_NO_RET(!HasUser(*app, id.c_str(), "Stale Roster"));
        }
    };
}

namespace {

// True when `state` lists a project with `key`, read under the picker's own lock.
bool PickerListsProject(SmatchetProjectPicker::State& state, const std::string& key) {
    std::lock_guard<std::mutex> lk(state.fetchMutex);
    return std::any_of(state.fetchedAll.Get().begin(), state.fetchedAll.Get().end(),
                       [&key](const RemoteProject& p) { return p.key == key; });
}

// Wait until the picker's load has fully settled; the worker holds a raw pointer to `state`, so a test
// must not destroy it before the in-flight flag drops.
bool WaitForPickerLoad(ImGuiTestContext* ctx, SmatchetProjectPicker::State& state) {
    return YieldUntil(ctx, 600, [&state]() { return state.fetchDone.load() && !state.fetchInFlight.load(); });
}

} // namespace

// OfflineFirst/ProjectPicker_OfflineShowsSavedProjects: the project picker's "All projects" list, once
// listed online, is saved (lookup_cache kind `projects`). Offline, a fresh picker (as after a restart)
// shows that saved list, marked as saved and carrying the offline failure for its cue and Retry, and
// sends no request — never "No projects found.".
static void RegisterOfflineFirstProjectPickerOfflineShowsSavedProjects(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "ProjectPicker_OfflineShowsSavedProjects");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }

        // Online: the live list comes back and is saved on the worker.
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        auto online = std::make_unique<SmatchetProjectPicker::State>();
        SmatchetProjectPicker::StartAllProjectsFetch(*online, *app);
        IM_CHECK_NO_RET(WaitForPickerLoad(ctx, *online));
        {
            std::lock_guard<std::mutex> lk(online->fetchMutex);
            IM_CHECK_NO_RET(!online->fetchFailed);
            IM_CHECK_NO_RET(!online->fetchFromSaved);
        }
        IM_CHECK_NO_RET(PickerListsProject(*online, "OFF"));

        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::TransportDown));
        smatchet_tests::GlobalFakeNetwork().ResetCounters();

        auto offline = std::make_unique<SmatchetProjectPicker::State>();
        SmatchetProjectPicker::StartAllProjectsFetch(*offline, *app);
        IM_CHECK_NO_RET(WaitForPickerLoad(ctx, *offline));
        {
            std::lock_guard<std::mutex> lk(offline->fetchMutex);
            IM_CHECK_NO_RET(offline->fetchFailed);
            IM_CHECK_NO_RET(offline->fetchFromSaved);
            IM_CHECK_NO_RET(!offline->fetchError.empty());
        }
        IM_CHECK_NO_RET(PickerListsProject(*offline, "OFF"));
        IM_CHECK_NO_RET(PickerListsProject(*offline, "SIDE"));
        IM_CHECK_NO_RET(smatchet_tests::GlobalFakeNetwork().CallsWhileDown() == 0);

        // Back online, the same picker reloads the list it skipped offline (the section asks every frame
        // it is open), and the rows are live again.
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        const bool reloaded = YieldUntil(ctx, 600, [app, &offline]() {
            SmatchetProjectPicker::StartAllProjectsFetch(*offline, *app);
            std::lock_guard<std::mutex> lk(offline->fetchMutex);
            return offline->fetchDone.load() && !offline->fetchInFlight.load() && !offline->fetchFailed;
        });
        IM_CHECK_NO_RET(reloaded);
        IM_CHECK_NO_RET(WaitForPickerLoad(ctx, *offline));
        {
            std::lock_guard<std::mutex> lk(offline->fetchMutex);
            IM_CHECK_NO_RET(!offline->fetchFromSaved);
        }
        IM_CHECK_NO_RET(PickerListsProject(*offline, "OFF"));
    };
}

namespace {

const char* kWatchersTestWindow = "SmatchetTest::OfflineWatchers";

// The watchers cell's async state for Watchers_OfflineKeepsSavedList. The test owns it (not g_ui), so
// the production grid's own watchers window is never touched.
TrackerGridFieldAsyncState& WatchersTestState() {
    static TrackerGridFieldAsyncState state;
    return state;
}

bool WindowIsLive(const char* title) {
    const ImGuiWindow* window = ImGui::FindWindowByName(title);
    return window != nullptr && window->Active;
}

// Click an issue's watchers "Load" button, then wait until the window's load has settled (true when it
// has): a finished request, or an offline click that sends none.
bool ClickWatchersLoad(ImGuiTestContext* ctx, const char* issueKey) {
    SmatchetToastManager::Instance().DismissAllLive();
    ctx->SetRef(kWatchersTestWindow);
    ctx->ItemClick((std::string("Load##watch_") + issueKey).c_str());
    return YieldUntil(ctx, 300, []() { return !WatchersTestState().watchersLoadInProgress; });
}

bool WatchersListHas(const char* displayName) {
    const std::vector<TrackerUser>& list = WatchersTestState().watchersLoadedList;
    return std::any_of(list.begin(), list.end(),
                       [displayName](const TrackerUser& user) { return user.DisplayName == displayName; });
}

} // namespace

// OfflineFirst/Watchers_OfflineKeepsSavedList: the watchers window keeps the list it loaded this session.
// Offline, Load sends no request and the saved list stays on screen marked offline (freshness cue);
// an issue with no saved list reads "not available" with the offline reason, never a stuck "Loading...".
// Back online, Load shows the live list again.
static void RegisterOfflineFirstWatchersOfflineKeepsSavedList(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Watchers_OfflineKeepsSavedList");
    t->GuiFunc = [](ImGuiTestContext*) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            return;
        }
        TrackerGridFieldAsyncState& state = WatchersTestState();
        ImGui::SetNextWindowSize(ImVec2(360, 90), ImGuiCond_Appearing);
        if (ImGui::Begin(kWatchersTestWindow)) {
            TrackerGridFieldDisplay::RenderWatchersField(*app, "OFF-1", std::string(), 200.0f, false, state);
            TrackerGridFieldDisplay::RenderWatchersField(*app, "OFF-2", std::string(), 200.0f, false, state);
        }
        ImGui::End();
        TrackerGridFieldDisplay::DrawWatchersListWindow(state);
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }
        TrackerGridFieldAsyncState& state = WatchersTestState();
        state.watchersPanelOpen = false;
        state.watchersSessionCache.clear();

        // Online: the live list shows, with no cue.
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        IM_CHECK_NO_RET(ClickWatchersLoad(ctx, "OFF-1"));
        IM_CHECK_NO_RET(state.watchersStatus.DataLive);
        IM_CHECK_NO_RET(!state.watchersStatus.LastLoadFailed);
        IM_CHECK_NO_RET(WatchersListHas("Wes Watcher"));
        IM_CHECK_NO_RET(WindowIsLive("Watchers"));

        // Offline: no request; the saved list stays, marked as offline.
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::TransportDown));
        smatchet_tests::GlobalFakeNetwork().ResetCounters();
        IM_CHECK_NO_RET(ClickWatchersLoad(ctx, "OFF-1"));
        IM_CHECK_NO_RET(state.watchersStatus.HaveData);
        IM_CHECK_NO_RET(!state.watchersStatus.DataLive);
        IM_CHECK_NO_RET(state.watchersStatus.LastLoadFailed);
        IM_CHECK_NO_RET(state.watchersStatus.LastErrorKind == TrackerErrorKind::Transport);
        IM_CHECK_NO_RET(!state.watchersStatus.Error.empty());
        IM_CHECK_NO_RET(WatchersListHas("Wes Watcher"));

        // Offline with nothing saved for the issue: nothing to show, and the reason instead of a spinner.
        IM_CHECK_NO_RET(ClickWatchersLoad(ctx, "OFF-2"));
        IM_CHECK_NO_RET(!state.watchersStatus.HaveData);
        IM_CHECK_NO_RET(state.watchersStatus.LastErrorKind == TrackerErrorKind::Transport);
        IM_CHECK_NO_RET(state.watchersLoadedList.empty());
        ctx->Yield(2); // the window draws the cue for the offline state
        IM_CHECK_NO_RET(WindowIsLive("Watchers"));
        IM_CHECK_NO_RET(smatchet_tests::GlobalFakeNetwork().CallsWhileDown() == 0);

        // Back online: Load brings the live list back.
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        IM_CHECK_NO_RET(ClickWatchersLoad(ctx, "OFF-1"));
        IM_CHECK_NO_RET(state.watchersStatus.DataLive);
        IM_CHECK_NO_RET(WatchersListHas("Wes Watcher"));
        state.watchersPanelOpen = false;
    };
}

namespace {

const char* kUserInfoGroupsRetry = "//User Info/groups_retry/Retry";

// Restores the g_ui User Info fields the test sets; closing first lets the window run its close cleanup
// against the live app.
struct UserInfoSessionGuard {
    bool ShowUserInfo = g_ui.showUserInfo;
    bool RequestPending = g_ui.userInfoRequestPending;
    std::string PaneId = g_ui.userInfoSourcePaneId;
    std::string DisplayName = g_ui.userInfoDisplayName;
    std::string Email = g_ui.userInfoEmail;
    std::string AccountId = g_ui.userInfoAccountId;
    ~UserInfoSessionGuard() {
        g_ui.showUserInfo = false;
        g_ui.userInfoRequestPending = RequestPending;
        g_ui.userInfoSourcePaneId = PaneId;
        g_ui.userInfoDisplayName = DisplayName;
        g_ui.userInfoEmail = Email;
        g_ui.userInfoAccountId = AccountId;
        g_ui.showUserInfo = ShowUserInfo;
    }
};

bool ItemPresent(ImGuiTestContext* ctx, const char* ref) {
    return ctx->ItemInfo(ref, ImGuiTestOpFlags_NoError).ID != 0;
}

} // namespace

// OfflineFirst/UserInfo_ForgetsThePersonOfAnotherLinearUser: a person opened from the rows of one Linear user, and what
// the tracker said about them, is gone once the settings name another user: from the open window, from a closed one
// that is opened again, and from a request the window has not taken yet (ADR 0028).
static void RegisterOfflineFirstUserInfoForgetsAnotherLinearUser(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "UserInfo_ForgetsThePersonOfAnotherLinearUser");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }
        UserInfoSessionGuard guard;
        const TrackerConfig savedCfg = g_ui.cfg;
        const TrackerConfig savedDisk = ConfigManager::Load();
        GridContextDepsAdapter deps(*app); // the fixture's pane, as if its rows were the first user's
        const std::string savedKey = deps.CacheBackendKey();
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        g_ui.cfg.LinearTeamKey = "ENG";
        const auto account = [](const char* apiKey, const char* user) {
            smatchet::linear_account::LinearAccount known;
            known.KeyHash = smatchet::linear_account::KeyHashOf(apiKey);
            known.Host = "api.linear.app";
            known.WorkspaceHash = smatchet::linear_account::IdHashOf("workspace", "org-1");
            known.UserHash = smatchet::linear_account::IdHashOf("user", user);
            return known;
        };
        IM_CHECK_NO_RET(ConfigManager::RememberLinearAccount(account("uitest-key", "user-1")));
        IM_CHECK_NO_RET(ConfigManager::RememberLinearAccount(account("uitest-other", "user-2")));
        g_ui.cfg.LinearAccounts = ConfigManager::Load().LinearAccounts;
        const auto useKey = [](const char* apiKey) { // saved too: a lookup reads the saved settings
            g_ui.cfg.LinearApiKey = apiKey;
            ConfigManager::Save(g_ui.cfg);
        };
        const char* const group = "//User Info/$$0/offline-devs";
        const auto open = [] {
            SmatchetUserInfoUi::Open(g_ui, g_ui.focusedPaneId, "Offline User", "offline.user@example.com",
                                     "acc-offline-user");
        };
        const auto showWindow = [ctx] {
            return YieldUntil(ctx, 300, [] {
                g_ui.showUserInfo = true;
                g_ui.requestUserInfoFocus = true;
                return WindowIsLive("User Info");
            });
        };
        for (const bool closedFirst : {false, true}) {
            useKey("uitest-key");
            deps.SetCacheBackendKey(smatchet::cache_keys::ResolvePaneCacheKey(g_ui.cfg, "Linear"));
            ctx->Yield(2);
            open();
            IM_CHECK_NO_RET(YieldUntil(ctx, 300, [ctx, group] {
                g_ui.requestUserInfoFocus = true;
                return ItemPresent(ctx, group);
            }));
            if (closedFirst) {
                g_ui.showUserInfo = false;
                ctx->Yield(3);
                IM_CHECK_NO_RET(showWindow());
                IM_CHECK_NO_RET(ItemPresent(ctx, group)); // the same user finds it again
                g_ui.showUserInfo = false;
                ctx->Yield(3);
            }
            useKey("uitest-other");
            ctx->Yield(3);
            IM_CHECK_NO_RET(!g_ui.showUserInfo);
            IM_CHECK_NO_RET(g_ui.userInfoDisplayName.empty());
            IM_CHECK_NO_RET(showWindow());
            ctx->Yield(3);
            IM_CHECK_NO_RET(!ItemPresent(ctx, group));
            g_ui.showUserInfo = false;
            ctx->Yield(3);
        }
        open(); // the pane still has the first user's key
        ctx->Yield(3);
        IM_CHECK_NO_RET(!g_ui.showUserInfo && !g_ui.userInfoRequestPending);
        IM_CHECK_NO_RET(g_ui.userInfoDisplayName.empty());

        ConfigManager::Save(savedDisk);
        g_ui.cfg = savedCfg;
        deps.SetCacheBackendKey(savedKey);
        ctx->Yield(2);
    };
}

// OfflineFirst/UserInfo_GroupsOfflineOfferRetry: opened offline, the User Info window sends no tracker
// request for groups or activity; the Groups section says why and offers Retry, which loads the groups
// once the tracker is back. A group expanded offline gets the same reason and Retry for its members.
static void RegisterOfflineFirstUserInfoGroupsOfflineOfferRetry(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "UserInfo_GroupsOfflineOfferRetry");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }
        UserInfoSessionGuard guard;
        SmatchetToastManager::Instance().DismissAllLive();

        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::TransportDown));
        smatchet_tests::GlobalFakeNetwork().ResetCounters();

        // Open the window the way the grid's user-cell menu does (acc-offline-user is in "offline-devs").
        g_ui.userInfoSourcePaneId = "main";
        g_ui.userInfoDisplayName = "Offline User";
        g_ui.userInfoEmail = "offline.user@example.com";
        g_ui.userInfoAccountId = "acc-offline-user";
        g_ui.userInfoRequestPending = true;
        g_ui.showUserInfo = true;
        const bool live = YieldUntil(ctx, 300, []() {
            g_ui.requestUserInfoFocus = true;
            return WindowIsLive("User Info");
        });
        IM_CHECK_NO_RET(live);
        if (!live) {
            return;
        }
        IM_CHECK_NO_RET(YieldUntil(ctx, 60, [ctx]() { return ItemPresent(ctx, kUserInfoGroupsRetry); }));
        IM_CHECK_NO_RET(smatchet_tests::GlobalFakeNetwork().CallsWhileDown() == 0);

        // Back online, Retry loads the groups and the error (with its Retry) goes away.
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->ItemClick(kUserInfoGroupsRetry);
        IM_CHECK_NO_RET(YieldUntil(ctx, 300, [ctx]() {
            return !ItemPresent(ctx, kUserInfoGroupsRetry) && ItemPresent(ctx, "//User Info/$$0/offline-devs");
        }));

        // Offline again, expanding the group sends no members request and offers Retry.
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::TransportDown));
        smatchet_tests::GlobalFakeNetwork().ResetCounters();
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->ItemClick("//User Info/$$0/offline-devs");
        IM_CHECK_NO_RET(
            YieldUntil(ctx, 60, [ctx]() { return ItemPresent(ctx, "//User Info/$$0/offline-devs/Retry"); }));
        IM_CHECK_NO_RET(smatchet_tests::GlobalFakeNetwork().CallsWhileDown() == 0);
    };
}

namespace {

const char* kHeldQueueTestWindow = "SmatchetTest::HeldQueue";

// Shared by the queue panel tests' GuiFunc (draws) and TestFunc (asserts). The engine hands
// control between the two, so they never run at the same time.
struct HeldQueueProbe {
    bool Draw = false;         ///< draw the Offline Queue panel in the test window this frame
    int HeldRowsLastDraw = -1; ///< held rows that panel drew on the last frame; -1 before the first draw
};

HeldQueueProbe& HeldQueueProbeState() {
    static HeldQueueProbe probe;
    return probe;
}

// The real Offline Queue panel, drawn in a test-owned window that fills the work area. The grid pane
// that normally hosts it is sized and shown by the dock layout, and a hidden or clipped table draws no
// rows, so the check must not depend on where that pane ended up.
void DrawQueuePanelProbe(ImGuiTestContext*) {
    HeldQueueProbe& probe = HeldQueueProbeState();
    AppController* app = SmatchetActiveUiTestAppController();
    if (!probe.Draw || !app) {
        return;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(viewport->WorkSize, ImGuiCond_Always);
    if (ImGui::Begin(kHeldQueueTestWindow, nullptr,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoFocusOnAppearing)) {
        // Count only this draw: the grid pane may draw the same panel in the same frame.
        SmatchetOfflineQueueActionsUi::ResetHeldRowsDrawnForTests();
        const bool drawn = DrawUnifiedOfflineQueuesPanel(*app, g_ui);
        probe.HeldRowsLastDraw = drawn ? SmatchetOfflineQueueActionsUi::HeldRowsDrawnForTests() : 0;
    }
    ImGui::End();
}

} // namespace

// OfflineFirst/Queue_HeldForAnotherSiteIsNeverSent (#2268): the cache is namespaced by tracker site and
// account. A queued comment and a queued create written for another site (here: another Jira host and
// account) are held — never sent to the active site, not dead-lettered — and the Offline Queue panel draws
// them as held.
static void RegisterOfflineFirstQueueHeldForAnotherSiteIsNeverSent(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Queue_HeldForAnotherSiteIsNeverSent");
    t->GuiFunc = DrawQueuePanelProbe;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        HeldQueueProbeState() = HeldQueueProbe();
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        BucketE::UiTestWriteScope writeScope;
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }
        const std::shared_ptr<ITrackerBackend> backend = app->BackendShared();
        auto* fake = dynamic_cast<smatchet_tests::FakeTrackerClient*>(backend.get());
        // The lookup-cache handle is the app's LocalCacheManager: write the other site's rows through it.
        const std::shared_ptr<LocalCacheManager> cache =
            std::dynamic_pointer_cast<LocalCacheManager>(app->LookupCacheShared());
        IM_CHECK_NO_RET(fake != nullptr);
        IM_CHECK_NO_RET(cache != nullptr);
        if (!fake || !cache) {
            return;
        }
        const std::string otherSite = "Jira@other-site.atlassian.net#000000000000";
        const std::vector<std::string> live = app->LiveCacheBackendKeys();
        IM_CHECK_NO_RET(std::find(live.begin(), live.end(), otherSite) == live.end());

        const std::size_t postsBefore = fake->AddCommentCalls().size();
        const std::size_t createsBefore = fake->CreateIssueCalls().size();
        // A comment written offline for the other site (its pane latched that site's key), and a create
        // queued for it.
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::TransportDown));
        PendingActionTarget otherTarget = app->LatchPendingActionTarget();
        otherTarget.BackendKey = otherSite;
        const PendingActionSubmitResult queued = app->SubmitOrQueueComment(otherTarget, "OFF-1", "for the other site");
        IM_CHECK_NO_RET(queued.K == PendingActionSubmitResult::Kind::Queued);
        const std::int64_t actionId = queued.QueueId;
        const std::int64_t createId = cache->EnqueuePendingCreate(otherSite, R"({"fields":{"summary":"other site"}})");
        // A comment written straight to the cache as well: the retry's reread must publish it too.
        const std::int64_t directActionId =
            cache->EnqueuePendingAction(otherSite, PendingActionKindWire(PendingActionKind::CommentAdd), "OFF-1",
                                        R"({"body":"written outside the queue service","created":1})", "pending");
        IM_CHECK_NO_RET(actionId > 0);
        IM_CHECK_NO_RET(createId > 0);
        IM_CHECK_NO_RET(directActionId > 0);
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);

        // Back online, replay runs, twice over: the other site's rows stay queued and nothing is sent. The
        // create and the direct comment were written straight to the cache, so they reach the published queue
        // views through the retry's reread, as rows another writer left in the database would.
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        app->RetryOfflineQueuesNow();
        const auto pendingListed = [app](std::int64_t id) {
            const auto snap = app->GetPendingActionsSnapshot();
            return std::any_of(snap->Pending.begin(), snap->Pending.end(),
                               [id](const PendingActionRecord& r) { return r.Id == id; });
        };
        const auto actionListed = [&pendingListed, actionId]() { return pendingListed(actionId); };
        const auto directActionListed = [&pendingListed, directActionId]() { return pendingListed(directActionId); };
        IM_CHECK_NO_RET(YieldUntil(ctx, 600, actionListed));
        IM_CHECK_NO_RET(YieldUntil(ctx, 600, directActionListed));
        ctx->Yield(60);
        app->RetryOfflineQueuesNow();
        ctx->Yield(60);
        IM_CHECK_NO_RET(actionListed());
        IM_CHECK_NO_RET(directActionListed());
        IM_CHECK_NO_RET(app->GetPendingActionsSnapshot()->Dead.empty());
        const std::vector<PendingCreate> creates = app->GetPendingCreates();
        IM_CHECK_NO_RET(std::any_of(creates.begin(), creates.end(),
                                    [createId](const PendingCreate& c) { return c.Id == createId; }));
        IM_CHECK_NO_RET(fake->AddCommentCalls().size() == postsBefore);
        IM_CHECK_NO_RET(fake->CreateIssueCalls().size() == createsBefore);

        // The Offline Queue panel draws all three rows as held in a single draw (see the GuiFunc).
        HeldQueueProbe& probe = HeldQueueProbeState();
        probe.Draw = true;
        bool drawnHeld = false;
        for (int frame = 0; frame < 120 && !drawnHeld; ++frame) {
            ctx->Yield();
            drawnHeld = probe.HeldRowsLastDraw >= 3;
        }
        probe.Draw = false;
        if (!drawnHeld) {
            ctx->LogError("held rows in the last panel draw: %d (want >= 3)", probe.HeldRowsLastDraw);
        }
        IM_CHECK_NO_RET(drawnHeld);

        // Never leak the rows into a later test.
        std::vector<std::int64_t> actionIds;
        for (const std::int64_t id : {actionId, directActionId}) {
            if (id > 0) {
                actionIds.push_back(id);
            }
        }
        if (!actionIds.empty()) {
            app->DiscardPendingActions(actionIds);
            IM_CHECK_NO_RET(YieldUntil(
                ctx, 600, [&actionListed, &directActionListed]() { return !actionListed() && !directActionListed(); }));
        }
        if (createId > 0) {
            app->DeletePendingCreates({createId});
        }
    };
}

// OfflineFirst/Queue_ActionButtonStaysWithItsRow (#3257): a button held down in the list of queued changes belongs to
// its row. When the row above it leaves the queue, the row below moves under the mouse; letting go must not press that
// row's button.
static void RegisterOfflineFirstQueueActionButtonStaysWithItsRow(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Queue_ActionButtonStaysWithItsRow");
    t->GuiFunc = DrawQueuePanelProbe;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        HeldQueueProbeState() = HeldQueueProbe();
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        AppController* app = SmatchetActiveUiTestAppController();
        const std::shared_ptr<LocalCacheManager> cache =
            app ? std::dynamic_pointer_cast<LocalCacheManager>(app->LookupCacheShared()) : nullptr;
        IM_CHECK_NO_RET(cache != nullptr);
        if (!cache) {
            return;
        }
        // Rows of a site no pane shows: they are never sent, so only this test changes the list.
        std::vector<std::int64_t> ids;
        for (const char* body : {"first", "second", "third"}) {
            ids.push_back(cache->EnqueuePendingAction(
                "Jira@other-site.atlassian.net#000000000000", PendingActionKindWire(PendingActionKind::CommentAdd),
                "OFF-1", std::string(R"({"body":")") + body + R"(","created":1})", "pending"));
        }
        app->RetryOfflineQueuesNow();
        const auto listed = [app]() { return app->GetPendingActionsSnapshot()->Pending.size(); };
        IM_CHECK_NO_RET(YieldUntil(ctx, 600, [&listed]() { return listed() == 3; }));

        HeldQueueProbeState().Draw = true;
        ctx->Yield(3);
        ctx->WindowFocus((std::string("//") + kHeldQueueTestWindow).c_str());
        ImGuiTestItemList items;
        ctx->GatherItems(&items, (std::string("//") + kHeldQueueTestWindow).c_str(), 99);
        std::vector<ImRect> buttons; // top to bottom, one "Discard" per row
        for (const ImGuiTestItemInfo& item : items) {
            if (std::strcmp(item.DebugLabel, "Discard") == 0) {
                buttons.push_back(item.RectFull);
            }
        }
        IM_CHECK_NO_RET(buttons.size() == 3);
        if (buttons.size() == 3 && listed() == 3) {
            std::sort(buttons.begin(), buttons.end(),
                      [](const ImRect& a, const ImRect& b) { return a.Min.y < b.Min.y; });
            SmatchetToastManager::Instance().DismissAllLive();
            ctx->MouseMoveToPos(buttons[1].GetCenter());
            ctx->MouseDown();
            const ImGuiID held = GImGui->ActiveId;
            IM_CHECK_NO_RET(held != 0);
            app->DiscardPendingActions({app->GetPendingActionsSnapshot()->Pending.front().Id});
            IM_CHECK_NO_RET(YieldUntil(ctx, 600, [&listed]() { return listed() == 2; }));
            ctx->Yield(2);
            IM_CHECK_NO_RET(GImGui->ActiveId == held); // still the second row's button, now one row higher
            ctx->MouseUp();
            ctx->Yield(3);
            IM_CHECK_NO_RET(listed() == 2); // the third row was not discarded
            IM_CHECK_NO_RET(SmatchetToastManager::Instance().LiveUndoableCount() == 0);
        }
        HeldQueueProbeState().Draw = false;
        app->DiscardPendingActions(ids);
        IM_CHECK_NO_RET(YieldUntil(ctx, 600, [&listed]() { return listed() == 0; }));
    };
}

// OfflineFirst/Queue_DiscardOffersUndoAndNeverSends (audit finding #90): Discard on a queued comment takes it off the
// list at once with no question asked. While its Undo is up a replay sends nothing; Undo puts the same row back, and a
// discard whose Undo has gone never reaches the tracker.
static void RegisterOfflineFirstQueueDiscardOffersUndoAndNeverSends(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "Queue_DiscardOffersUndoAndNeverSends");
    t->GuiFunc = DrawQueuePanelProbe;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        HeldQueueProbeState() = HeldQueueProbe();
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        BucketE::UiTestWriteScope writeScope;
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const std::shared_ptr<ITrackerBackend> backend = app->BackendShared();
        auto* fake = dynamic_cast<smatchet_tests::FakeTrackerClient*>(backend.get());
        IM_CHECK(fake != nullptr);
        IM_CHECK(app->GetPendingActionsSnapshot()->Pending.empty());
        const std::size_t postsBefore = fake->AddCommentCalls().size();

        IM_CHECK(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK(WaitForConnectivity(ctx, *app, TrackerConnectivityState::TransportDown));
        const PendingActionSubmitResult queued =
            app->SubmitOrQueueComment(app->LatchPendingActionTarget(), "OFF-1", "discard me");
        IM_CHECK(queued.K == PendingActionSubmitResult::Kind::Queued);
        const auto listed = [app, &queued]() {
            const auto snap = app->GetPendingActionsSnapshot();
            return snap->Pending.size() == 1 && snap->Pending[0].Id == queued.QueueId;
        };
        const auto gone = [app]() {
            const auto snap = app->GetPendingActionsSnapshot();
            return snap->Pending.empty() && snap->Dead.empty();
        };
        const char* const kDiscard = "//SmatchetTest::HeldQueue/**/Discard";
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        toasts.DismissAllLive();
        HeldQueueProbeState().Draw = true;
        ctx->Yield(2);

        ctx->ItemClick(kDiscard);
        IM_CHECK_NO_RET(YieldUntil(ctx, 300, gone));
        IM_CHECK_NO_RET(toasts.LiveUndoableCount() == 1);
        IM_CHECK_NO_RET(toasts.UndoNewest());
        IM_CHECK_NO_RET(YieldUntil(ctx, 300, listed)); // the same row, not a copy

        ctx->ItemClick(kDiscard);
        IM_CHECK_NO_RET(YieldUntil(ctx, 300, gone));
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        app->RetryOfflineQueuesNow();
        ctx->Yield(60);
        IM_CHECK_NO_RET(fake->AddCommentCalls().size() == postsBefore);
        toasts.CommitPendingUndos();
        app->RetryOfflineQueuesNow();
        ctx->Yield(60);
        IM_CHECK_NO_RET(fake->AddCommentCalls().size() == postsBefore);
        IM_CHECK_NO_RET(gone());
        HeldQueueProbeState().Draw = false;
        ctx->Yield();
    };
}

namespace {

// Copies the focused pane's row `issueId` into `out`; false when the pane does not show it.
bool FindActiveTicket(AppController& app, const char* issueId, CachedTicket& out) {
    const auto snap = app.GetActiveTicketsSnapshot();
    if (!snap) {
        return false;
    }
    const auto it =
        std::find_if(snap->begin(), snap->end(), [issueId](const CachedTicket& t) { return t.id == issueId; });
    if (it == snap->end()) {
        return false;
    }
    out = *it;
    return true;
}

} // namespace

// OfflineFirst/QuickCreate_QueuedSaysWhyItWaits: a Quick Create that was not sent is queued. The toast tells an
// unreachable tracker from settings that were changed before it was sent.
static void RegisterOfflineFirstQuickCreateQueuedSaysWhyItWaits(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "QuickCreate_QueuedSaysWhyItWaits");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        const char* const reasons[] = {nullptr, smatchet::ui::WaitsForSettingsText(true, false),
                                       smatchet::ui::WaitsForSettingsText(false, true)};
        for (const char* const reason : reasons) {
            const bool held = reason != nullptr;
            SmatchetToastManager::Instance().ClearHistory();
            IssueCreateResult queued;
            queued.QueuedOfflineId = 7;
            queued.HeldForAccount = reason == reasons[1];
            queued.HeldForSite = reason == reasons[2];
            std::promise<IssueCreateResult> done;
            done.set_value(queued);
            g_ui.quickCreateFuture = done.get_future();
            g_ui.quickCreateInFlight = true;
            IM_CHECK_NO_RET(YieldUntil(ctx, 60, []() { return !g_ui.quickCreateInFlight; }));
            const char* const text =
                held ? reason
                     : SmatchetLocalization::T("quickcreate.queued_offline", "Offline detected; queued for replay.");
            const ToastHistoryEntry* const toast = toast_ui_test::FindToast(text);
            IM_CHECK_NO_RET(toast != nullptr && toast->Type == (held ? ToastType::Warning : ToastType::Info));
        }
    };
}

// OfflineFirst/UpdateTicket_ShowsNowAndSavesInOrder: UpdateTicket patches the grid row at once and writes
// the local cache on a worker (Pillar 2: no SQLite on the UI thread). Two quick updates of one ticket land
// in call order, and the saved row applied to the grid after the last save keeps the latest row.
static void RegisterOfflineFirstUpdateTicketShowsNowAndSavesInOrder(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "UpdateTicket_ShowsNowAndSavesInOrder");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }
        const std::shared_ptr<LocalCacheManager> cache =
            std::dynamic_pointer_cast<LocalCacheManager>(app->LookupCacheShared());
        CachedTicket original;
        IM_CHECK_NO_RET(cache != nullptr);
        IM_CHECK_NO_RET(FindActiveTicket(*app, "OFF-2", original));
        if (!cache || original.id.empty()) {
            return;
        }
        const std::string backendKey = app->FocusedCacheBackendKey();
        const auto savedSummary = [&cache, &backendKey]() {
            CachedTicket row;
            return cache->TryGetTicket(backendKey, "OFF-2", row) ? row.GetFieldValue("summary") : std::string();
        };
        const auto shownSummary = [app]() {
            CachedTicket row;
            return FindActiveTicket(*app, "OFF-2", row) ? row.GetFieldValue("summary") : std::string();
        };

        CachedTicket first = original;
        first.fieldValues["summary"] = "update ticket first";
        CachedTicket second = original;
        second.fieldValues["summary"] = "update ticket second";
        app->UpdateTicket(first);
        IM_CHECK_NO_RET(shownSummary() == "update ticket first"); // shown before any cache round trip
        app->UpdateTicket(second);
        IM_CHECK_NO_RET(shownSummary() == "update ticket second");
        IM_CHECK_NO_RET(YieldUntil(ctx, 300, [&savedSummary]() { return savedSummary() == "update ticket second"; }));
        // Settled: the saves ran in call order and the re-read kept the latest row.
        ctx->Yield(10);
        IM_CHECK_NO_RET(savedSummary() == "update ticket second");
        IM_CHECK_NO_RET(shownSummary() == "update ticket second");

        const std::string originalSummary = original.GetFieldValue("summary");
        app->UpdateTicket(original);
        IM_CHECK_NO_RET(
            YieldUntil(ctx, 300, [&savedSummary, &originalSummary]() { return savedSummary() == originalSummary; }));
    };
}

// OfflineFirst/BulkPrefetch_FailureBacksOff: the bulk-import panel asks for its keys every frame. A failed
// prefetch holds its keys back for the lookup backoff instead of resending each frame, and a connectivity
// recovery clears the backoff so the next ask fetches again.
static void RegisterOfflineFirstBulkPrefetchFailureBacksOff(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "BulkPrefetch_FailureBacksOff");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }
        const std::shared_ptr<ITrackerBackend> backend = app->BackendShared();
        auto* fake = dynamic_cast<smatchet_tests::FakeTrackerClient*>(backend.get());
        IM_CHECK_NO_RET(fake != nullptr);
        if (!fake) {
            return;
        }
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        // Put the fixture's script back however the test ends.
        struct RestoreScript {
            smatchet_tests::FakeTrackerClient* Fake;
            bool Ok;
            std::vector<CachedTicket> Tickets;
            ~RestoreScript() { Fake->SetFetchIssuesForKeysResult(Ok, Tickets); }
        } restore{fake, fake->FetchIssuesForKeysScriptedOk(), fake->FetchIssuesForKeysScriptedTickets()};
        fake->SetFetchIssuesForKeysError(TrackerErrorServer("fake bulk prefetch failure", 503));

        // A key no other path fetches, so its count is this test's alone.
        const char* key = "OFF-404";
        const int before = fake->FetchIssuesForKeysCallsFor(key);
        const auto settled = [app, key]() { return !app->IsBulkImportPrefetchInFlight(key); };
        app->PrefetchIssueTicketsForKeys({key}, true);
        IM_CHECK_NO_RET(YieldUntil(ctx, 300, settled));
        IM_CHECK_NO_RET(fake->FetchIssuesForKeysCallsFor(key) == before + 1);

        // Asked again every frame, as the panel does: nothing is resent inside the backoff.
        for (int i = 0; i < 30; ++i) {
            app->PrefetchIssueTicketsForKeys({key}, true);
            ctx->Yield();
        }
        IM_CHECK_NO_RET(YieldUntil(ctx, 300, settled));
        IM_CHECK_NO_RET(fake->FetchIssuesForKeysCallsFor(key) == before + 1);

        // Down and back up: the frame loop consumes the recovery, which clears the backoff.
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::TransportDown));
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        ctx->Yield(2);
        app->PrefetchIssueTicketsForKeys({key}, true);
        IM_CHECK_NO_RET(YieldUntil(ctx, 300, settled));
        IM_CHECK_NO_RET(fake->FetchIssuesForKeysCallsFor(key) == before + 2);
    };
}

// OfflineFirst/PendingCue_GridRowShowsPending: a row with a queued offline edit shows the "pending" cue in the real
// grid, and only that row. Locks the grid's three wires of the cue (SmatchetActiveProjectGridTable.cpp,
// drawActiveProjectGridRows): RefreshPendingOverlay (the index is built from the queue snapshots), the pane's
// cacheBackendKey (every row lookup is keyed by it) and the per-row PendingRowCueFor assignment. Dropping any one
// makes the label vanish, which this test sees through the probe the key cell raises when it draws the label.
static void RegisterOfflineFirstPendingCueGridRowShowsPending(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", "PendingCue_GridRowShowsPending");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        BucketE::UiTestWriteScope writeScope; // the queue write must land: a rejected write would pass vacuously
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }
        const std::shared_ptr<const TrackerField> foundStatusField = app->FindFieldSnapshotById("status");
        const auto tickets = app->GetActiveTicketsSnapshot();
        IM_CHECK_NO_RET(foundStatusField != nullptr);
        IM_CHECK_NO_RET(tickets != nullptr);
        if (!foundStatusField || !tickets) {
            return;
        }
        const TrackerField statusField = *foundStatusField;
        const auto ticketIt = std::find_if(tickets->begin(), tickets->end(),
                                           [](const CachedTicket& ticket) { return ticket.id == "OFF-1"; });
        const auto otherIt = std::find_if(tickets->begin(), tickets->end(),
                                          [](const CachedTicket& ticket) { return ticket.id == "OFF-2"; });
        IM_CHECK_NO_RET(ticketIt != tickets->end());
        IM_CHECK_NO_RET(otherIt != tickets->end());
        IM_CHECK_NO_RET(FindQueuedEdit(app->GetPendingFieldEdits(), "OFF-1", "status") == nullptr);
        if (ticketIt == tickets->end() || otherIt == tickets->end()) {
            return;
        }

        // The grid body is replaced by the welcome state until the backend has been reachable once; set the flag for
        // the test (restored on exit) so the rows are what is under test.
        const char* const kGrid = "Smatchet - Active Project";
        struct Restore {
            bool Reachable;
            ~Restore() { g_ui.cfg.BackendHasBeenReachable = Reachable; }
        } restore{g_ui.cfg.BackendHasBeenReachable};
        g_ui.cfg.BackendHasBeenReachable = true;
        const bool primaryLive = YieldUntil(ctx, 300, [kGrid]() {
            g_ui.requestActiveProjectFocus = true;
            const ImGuiWindow* win = ImGui::FindWindowByName(kGrid);
            return win != nullptr && win->Active;
        });
        IM_CHECK_NO_RET(primaryLive);

        // The focused pane shows the Offline Queue panel above its table once an edit is queued, and the headless dock
        // slot is too short for panel plus rows. So open a second pane (it takes focus, and with it the panel) and
        // split it to the right of the primary: the primary is then an unfocused pane, which draws its rows with no
        // panel above them. The edit is queued from the new pane; the overlay is keyed by (cache key, issue), so the
        // primary's row for the same issue shows the cue.
        g_ui.cfg.WhisperSetupCompleted = true; // keep the first-run banner off the pane header
        g_ui.paneAddRequest.sourceId = "main";
        const bool paneAdded = YieldUntil(
            ctx, 300, []() { return g_ui.gridPanes.size() == 2 && !g_ui.gridPanes[1].cachedWindowName.empty(); });
        IM_CHECK_NO_RET(paneAdded);
        if (!paneAdded) {
            return;
        }
        const std::string paneTwoId = g_ui.gridPanes[1].id;
        const std::string paneTwoName = g_ui.gridPanes[1].cachedWindowName;
        struct PaneCleanup {
            std::string Id;
            ~PaneCleanup() {
                if (GridPane* pane = FindGridPaneById(g_ui.gridPanes, Id)) {
                    pane->open = false; // closed as the tab X would; the host sweep removes it
                }
            }
        } paneCleanup{paneTwoId};
        const bool paneTwoLive = YieldUntil(ctx, 300, [&paneTwoName]() {
            const ImGuiWindow* win = ImGui::FindWindowByName(paneTwoName.c_str());
            return win != nullptr && win->Active;
        });
        IM_CHECK_NO_RET(paneTwoLive);
        if (!paneTwoLive) {
            return;
        }
        // The new window takes ImGui focus; docking is driven only once it has been drawn (and focused) for a frame.
        IM_CHECK_NO_RET(YieldUntil(ctx, 300, [paneTwoId]() { return g_ui.focusedPaneId == paneTwoId; }));
        ctx->Yield(3);
        const std::string paneTwoAbsRef = std::string("//") + paneTwoName;
        const std::string primaryAbsRef = std::string("//") + kGrid;
        ctx->DockInto(paneTwoAbsRef.c_str(), primaryAbsRef.c_str(), ImGuiDir_Right);
        const bool bothVisible = YieldUntil(ctx, 300, [&paneTwoName, kGrid]() {
            const ImGuiWindow* one = ImGui::FindWindowByName(kGrid);
            const ImGuiWindow* two = ImGui::FindWindowByName(paneTwoName.c_str());
            return one != nullptr && one->Active && two != nullptr && two->Active;
        });
        IM_CHECK_NO_RET(bothVisible);
        const bool tableLive = YieldUntil(ctx, 300, []() { return LiveTicketGridTable() != nullptr; });
        IM_CHECK_NO_RET(tableLive);

        // Offline, so the queued edit stays queued while the grid draws.
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::TransportDown));

        // Nothing is queued yet: no row shows the cue.
        ResetPendingRowCuesDrawnForTests();
        ctx->Yield(10);
        IM_CHECK_NO_RET(PendingRowCueDrawnForTests("OFF-1") == 0);

        PendingFieldEdit edit;
        edit.IssueId = "OFF-1";
        edit.Field = statusField;
        edit.Values = {"2"};
        edit.OriginalValue = ticketIt->GetFieldValue("status");
        edit.HasOriginalValue = true;
        ProcessGridFieldEdits(*app, g_ui, {edit}, false);
        IM_CHECK_NO_RET(YieldUntil(
            ctx, 120, [app]() { return FindQueuedEdit(app->GetPendingFieldEdits(), "OFF-1", "status") != nullptr; }));

        // The grid draws the "pending" label on the edited row (queued, so not the red "not sent"), not on the other.
        const bool cueDrawn = YieldUntil(ctx, 300, []() {
            g_ui.cfg.BackendHasBeenReachable = true;
            return PendingRowCueDrawnForTests("OFF-1") != 0;
        });
        if (!cueDrawn) {
            const std::string paneKey = app->PaneCacheBackendKey(g_ui.focusedPaneId);
            ctx->LogError(
                "the grid never drew the pending cue for OFF-1 (overlay not built, wrong cache key, or the "
                "per-row cue not assigned): pane_key='%s' overlay_row=%d held_snapshot_rows=%d "
                "live_snapshot_rows=%d table_live=%d",
                paneKey.c_str(), static_cast<int>(g_ui.pendingOverlay.Row(paneKey, "OFF-1")),
                g_ui.pendingOverlayQueueSnap ? static_cast<int>(g_ui.pendingOverlayQueueSnap->PendingEdits.size()) : -1,
                static_cast<int>(app->GetOfflineQueueSnapshot()->PendingEdits.size()),
                LiveTicketGridTable() != nullptr ? 1 : 0);
        }
        IM_CHECK_NO_RET(cueDrawn);
        IM_CHECK_NO_RET(PendingRowCueDrawnForTests("OFF-1") == 1);
        IM_CHECK_NO_RET(PendingRowCueDrawnForTests("OFF-2") == 0);

        // Back online: the edit is sent and the queue drains, so no row is left pending for a later test.
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        const bool drained = YieldUntil(
            ctx, 900, [app]() { return FindQueuedEdit(app->GetPendingFieldEdits(), "OFF-1", "status") == nullptr; });
        if (!drained) {
            const std::vector<PendingFieldEditRecord> leftover = app->GetPendingFieldEdits();
            const PendingFieldEditRecord* row = FindQueuedEdit(leftover, "OFF-1", "status");
            if (row) {
                app->DeletePendingFieldEdits({row->Id}); // never leak the row into a retry or a later test
            }
        }
        IM_CHECK_NO_RET(drained);
        ResetPendingRowCuesDrawnForTests();
    };
}

namespace {

constexpr const char* kGridWindow = "//Smatchet - Active Project";
constexpr const char* kDraftRowCreate = "**/newissue_draft_id/Create";

// The path of the grid header's "+ New Issue" button (its label is the icon when the icon font is loaded), or "".
std::string HeaderNewIssueButton(ImGuiTestContext* ctx) {
    const std::string window = kGridWindow;
    for (const char* label : {ICON_FA_PEN_TO_SQUARE "##+ New Issue", "+ New Issue"}) {
        const std::string path = window + "/" + label;
        if (ctx->ItemExists(path.c_str())) {
            return path;
        }
    }
    return std::string();
}

// The full-pane "Couldn't load issues" state, drawn in place of the table; null while it is not shown.
const ImGuiWindow* GridErrorStateWindow() {
    for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
        if (window->WasActive && std::strstr(window->Name, "##GridErrorState") != nullptr) {
            return window;
        }
    }
    return nullptr;
}

bool GridErrorStateShown() { return GridErrorStateWindow() != nullptr; }

// The block's width is given in desktop pixels; the phone layout's larger text gets all the width there is. The
// window is wider than that desktop width, or both layouts would look the same.
void CheckErrorStateFillsThePhoneWidth(ImGuiTestContext* ctx) {
    const UiMode before = g_ui.cfg.UiMode;
    g_ui.cfg.UiMode = UiMode::Mobile;
    ctx->Yield(12);
    const bool shown = YieldUntil(ctx, 60, [] { return GridErrorStateShown(); });
    const ImGuiWindow* block = GridErrorStateWindow();
    const float width = block != nullptr ? block->Size.x : 0.0f;
    const float room = block != nullptr ? block->ParentWindow->WorkRect.GetWidth() : 0.0f;
    g_ui.cfg.UiMode = before;
    ctx->Yield(12);
    IM_CHECK_NO_RET(shown);
    IM_CHECK_GT_NO_RET(room, 500.0f);
    IM_CHECK_GE_NO_RET(width, room - 1.0f);
}

void CloseNewIssueRow(AppController& app) {
    ImGui::ClearActiveID();
    g_ui.newIssueDraftActive = false;
    g_ui.newIssueDraft = IssueDraft{};
    g_ui.newIssueDraftEditBufs.clear();
    ForgetNewIssueRowDraft();
    smatchet::drafts::Erase("newissue.row", NewIssueRowDraftScope(app));
}

} // namespace

// OfflineFirst/NewIssue_UnderTheErrorBannerIsQueued: the red tracker-error banner stops grid edits, not a new issue.
// The header button stays, a click opens the row, and Create with the tracker unreachable saves the draft to the
// offline queue. The Read-only preference still takes the button and the row away; turned on while Create runs
// (kReadOnlyMidCreate), it hides the row but the finished create still closes the draft.
// The driver runs the first case a second time on a tracker with no issues, where the error state fills the pane: the
// draft keeps the table up under a line that says why it is empty and offers Retry.
template <bool kReadOnlyMidCreate>
void RegisterOfflineFirstNewIssueUnderErrorBanner(ImGuiTestEngine* engine, const char* name) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "OfflineFirst", name);
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OfflineFirstFixtureActive(ctx)) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        BucketE::UiTestWriteScope writeScope;
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }
        const TrackerConfig cfg = ConfigManager::Load();
        const auto bannerIsError = [app] {
            return app->GetTrackerConnectivityBannerForUi(nullptr).Kind == TrackerConnectivityBannerForUi::Level::Error;
        };
        const auto refuseCatalog = [app] {
            app->SetFieldCatalog(std::vector<TrackerField>(), std::vector<TrackerComponent>(),
                                 "the tracker refused the field catalog", /*errorTransient=*/false);
        };
        struct BannerOff { // the first-run dictation banner covers the header button
            bool Saved = g_ui.cfg.WhisperSetupCompleted;
            BannerOff() { g_ui.cfg.WhisperSetupCompleted = true; }
            ~BannerOff() { g_ui.cfg.WhisperSetupCompleted = Saved; }
        } bannerOff;
        CloseNewIssueRow(*app);
        SmatchetToastManager::Instance().DismissAllLive();
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        IM_CHECK_NO_RET(app->GetPendingCreates().empty());
        const bool noIssues = app->GetActiveTicketsSnapshot()->empty();
        IM_CHECK_NO_RET(noIssues == EmptyOfflineFixture());
        const std::string retry = std::string(kGridWindow) + "/Retry";

        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        refuseCatalog();
        g_ui.requestActiveProjectFocus = true;
        ctx->Yield(5);
        IM_CHECK_NO_RET(bannerIsError());
        // A reload that still runs shows the loading state first.
        IM_CHECK_NO_RET(YieldUntil(ctx, 60, [&] { return GridErrorStateShown() == noIssues; }));
        if (noIssues) {
            CheckErrorStateFillsThePhoneWidth(ctx);
            g_ui.requestActiveProjectFocus = true;
            ctx->Yield(5);
        }

        g_ui.cfg.ReadOnlyMode = true;
        ctx->Yield(3);
        IM_CHECK_NO_RET(HeaderNewIssueButton(ctx).empty());
        g_ui.cfg.ReadOnlyMode = false;
        ctx->Yield(3);

        const std::string button = HeaderNewIssueButton(ctx);
        IM_CHECK_NO_RET(!button.empty());
        if (!button.empty()) {
            SmatchetToastManager::Instance().DismissAllLive();
            ctx->ItemClick(button.c_str());
        } else {
            g_ui.newIssueDraftActive = true; // Ctrl+N opens the draft without the button: the row must show as well
        }
        IM_CHECK_NO_RET(YieldUntil(ctx, 60, [] { return g_ui.newIssueDraftActive; }));
        g_ui.newIssueScrollDraftRowIntoViewPending = true;
        ctx->SetRef(kGridWindow);
        const bool rowShown = YieldUntil(ctx, 120, [ctx] { return ctx->ItemExists(kDraftRowCreate); });
        IM_CHECK_NO_RET(rowShown);
        // Opening the row reloads the catalog, which offline turns the refusal into a softer notice: refuse again, so
        // Create is pressed under the error banner.
        ctx->Yield(30);
        ImGui::ClearActiveID(); // the focused Summary box would write its empty text back
        ctx->Yield(2);
        g_ui.newIssueDraft.ProjectKey = "OFF";
        g_ui.newIssueDraft.IssueTypeName = "Task";
        g_ui.newIssueDraft.FieldValues["issuetype"] = "Task";
        g_ui.newIssueDraft.FieldValues["summary"] = "Drafted under the banner";
        g_ui.newIssueDraftEditBufs.clear();
        IM_CHECK_NO_RET(YieldUntil(ctx, 60, [&] { // a reload that is still running can answer after the refusal
            refuseCatalog();
            ctx->Yield(3);
            return bannerIsError();
        }));
        IM_CHECK_NO_RET(!GridErrorStateShown());
        IM_CHECK_NO_RET(YieldUntil(ctx, 60, [&] { return ctx->ItemExists(retry.c_str()) == noIssues; }));
        if (rowShown) {
            SmatchetToastManager::Instance().DismissAllLive();
            ctx->ItemClick(kDraftRowCreate);
            g_ui.cfg.ReadOnlyMode = kReadOnlyMidCreate;
            const bool queued = YieldUntil(ctx, 600, [app] { return !app->GetPendingCreates().empty(); });
            if (!queued) {
                ctx->LogError("the draft was not queued: '%s'", g_ui.gridEditError.c_str());
            }
            IM_CHECK_NO_RET(queued);
            IM_CHECK_NO_RET(YieldUntil(ctx, 120, [] { return !g_ui.newIssueDraftActive; }));
            g_ui.cfg.ReadOnlyMode = false;
            IM_CHECK_NO_RET(YieldUntil(ctx, 60, [&] { // back once the draft is gone
                refuseCatalog();
                ctx->Yield(3);
                return GridErrorStateShown() == noIssues;
            }));
        }

        // Never leak the row, the draft or the banner into a retry or a later test.
        std::vector<std::int64_t> ids;
        for (const PendingCreate& row : app->GetPendingCreates()) {
            IM_CHECK_NO_RET(row.Payload.find("Drafted under the banner") != std::string::npos);
            ids.push_back(row.Id);
        }
        app->DeletePendingCreates(ids);
        CloseNewIssueRow(*app);
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(app->RefreshFieldCatalog(cfg));
        IM_CHECK_NO_RET(WaitForConnectivity(ctx, *app, TrackerConnectivityState::AuthenticatedReachable));
        IM_CHECK_NO_RET(!bannerIsError());
    };
}

extern "C" void SmatchetRegisterOfflineFirstTests(ImGuiTestEngine* engine) {
    RegisterOfflineFirstCatalogSurvivesTransportDown(engine);
    RegisterOfflineFirstStatusComboOfflineShowsOptions(engine);
    RegisterOfflineFirstStatusEditOfflineQueuesThenReplays(engine);
    RegisterOfflineFirstRawHtmlEditIsSentAsHtml(engine);
    RegisterOfflineFirstCommentsOfflineShowsCachedThread(engine);
    RegisterOfflineFirstCommentsPostedOfflineReplays(engine);
    RegisterOfflineFirstCommentsOfUnfocusedPaneReplay(engine);
    RegisterOfflineFirstWorklogOfflineQueues(engine);
    RegisterOfflineFirstComponentsOfflineShowsSavedOptions(engine);
    RegisterOfflineFirstUsersRestoredFromSavedRoster(engine);
    RegisterOfflineFirstUsersRosterSavesInOrder(engine);
    RegisterOfflineFirstProjectPickerOfflineShowsSavedProjects(engine);
    RegisterOfflineFirstWatchersOfflineKeepsSavedList(engine);
    RegisterOfflineFirstUserInfoGroupsOfflineOfferRetry(engine);
    RegisterOfflineFirstUserInfoForgetsAnotherLinearUser(engine);
    RegisterOfflineFirstQueueHeldForAnotherSiteIsNeverSent(engine);
    RegisterOfflineFirstQueueActionButtonStaysWithItsRow(engine);
    RegisterOfflineFirstQueueDiscardOffersUndoAndNeverSends(engine);
    RegisterOfflineFirstQuickCreateQueuedSaysWhyItWaits(engine);
    RegisterOfflineFirstUpdateTicketShowsNowAndSavesInOrder(engine);
    RegisterOfflineFirstBulkPrefetchFailureBacksOff(engine);
    RegisterOfflineFirstPendingCueGridRowShowsPending(engine);
    RegisterOfflineFirstNewIssueUnderErrorBanner<false>(engine, "NewIssue_UnderTheErrorBannerIsQueued");
    RegisterOfflineFirstNewIssueUnderErrorBanner<true>(engine, "NewIssue_ReadOnlyTurnedOnMidCreateStillSettles");
}

#endif // SMATCHET_BUILD_UI_TESTS
