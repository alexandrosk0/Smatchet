// preferences_tracker_switch.test.cpp — bucket-E coverage for the Preferences
// tracker-backend switch (the last open backlog item of
// docs/plans/shipped/github-tracker-backend.md § Remaining). Guards the
// TicketSyncService::SwapBackendIfTrackerChanged contract the Preferences
// "Save & Sync" flow drives: a TrackerType change must swap the live backend
// INSTANCE to the requested kind and clear the in-memory ActiveTickets so the
// old backend's rows never linger in the grid — the cross-kind stale-grid bug
// once latent for Jira↔Plane; a future fifth tracker missing its swap branch
// regresses exactly here.
//
// Registered under the "JiraDeterministic" group so the existing
// scripts/dev/test-ui-jira-deterministic-backend.sh driver + CI bucket-E
// Jira-fixture lane run it with the SMATCHET_TEST_JIRA_BACKEND_FIXTURE boot they
// already provide. Under that fixture the ScriptedTrackerBackendFactory serves the
// deterministic Jira client for "Jira" and a bare FakeTrackerClient(<kind>) for
// any other kind — so the switch is fully observable: the GitHub-kind backend
// reports GetTrackerType()=="GitHub" and fetches zero tickets, and switching back
// re-serves the fixture rows (CreateClient() is fresh-per-call).
//
// APP-STATE-COUPLED like the sibling deterministic-backend tests: it drives
// AppController::SyncWithBackend with a TrackerType-changed config override — the
// exact call SmatchetUI::onPreferencesSaveAndSync makes after the dropdown edit —
// and asserts on BackendShared() / GetActiveTickets(), not on ImGui item labels
// (the Save & Sync footer button's composed icon-leading ID is documented as a
// non-stable probe in funcsize_window_render_smoke.test.cpp).

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h" // SmatchetActiveUiTestAppController
#include "Config/JiraBackendInstancesPure.h"
#include "ConfigManager.h"
#include "FakeTrackerClient.h" // the fixture backend's type, and the domains it was asked for
#include "ITrackerBackend.h"
#include "SmatchetUiSession.h"

#include "imgui.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

extern UiDrawSession g_ui;

namespace {

// Yield frames until predicate returns true or the frame budget is exhausted.
template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

// True if the fixture env var was set — tests skip without it.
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

bool HasTicket(const std::vector<CachedTicket>& tickets, const char* id) {
    for (const auto& row : tickets) {
        if (row.id == id) {
            return true;
        }
    }
    return false;
}

std::string LiveBackendType(AppController* app) {
    const std::shared_ptr<ITrackerBackend> backend = app->BackendShared();
    return backend ? backend->Connectivity().GetTrackerType() : std::string();
}

// Run one backend switch through the exact entry point the Preferences Save & Sync
// flow uses, then wait for the resulting sync to settle.
void SwitchTrackerTo(ImGuiTestContext* ctx, AppController* app, const char* trackerType) {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = trackerType;
    app->SyncWithBackend(&cfg);
    // No views are passed, so they are read on a worker first; the backend swap and the fetch follow from there. Wait
    // on the pending request as well as the session: IsStreamingSyncActive() is false until the session starts.
    IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !app->IsSyncPendingOrActive(); }));
}

} // namespace

// ---------------------------------------------------------------------------
// TrackerSwitch_SwapsBackendAndClearsStaleTickets
// Round-trip: Jira fixture rows in the grid → switch to GitHub → the live
// backend instance is a NEW object of the requested kind and no Jira row
// lingers → switch back to Jira → the fixture rows return. Round-trip keeps
// the test self-restoring for whatever runs after it in this group.
// ---------------------------------------------------------------------------
static void RegisterTrackerSwitchSwapsBackend(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "JiraDeterministic", "TrackerSwitch_SwapsBackendAndClearsStaleTickets");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureEnvSet()) {
            ctx->LogInfo("SKIP: SMATCHET_TEST_JIRA_BACKEND_FIXTURE not set — fixture backend absent");
            return;
        }
        AppController* app = SmatchetActiveUiTestAppController();
        if (!app) {
            IM_CHECK_NO_RET(app != nullptr);
            return;
        }

        // Phase 1 — baseline: the Jira fixture populates the grid.
        app->SyncWithBackend();
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !app->IsSyncPendingOrActive(); }));
        IM_CHECK_NO_RET(HasTicket(app->GetActiveTickets(), "SMAT-1"));
        const std::shared_ptr<ITrackerBackend> jiraBackend = app->BackendShared();
        IM_CHECK_NO_RET(jiraBackend != nullptr);

        // Phase 2 — switch to GitHub. The backend must be a NEW instance of the
        // requested kind (the swap the Preferences dropdown drives), and the old
        // backend's rows must not linger: the GitHub-kind fake fetches nothing and
        // the GitHub cache namespace is fresh, so a correctly-cleared grid is empty.
        SwitchTrackerTo(ctx, app, "GitHub");
        const std::shared_ptr<ITrackerBackend> githubBackend = app->BackendShared();
        IM_CHECK_NO_RET(githubBackend != nullptr);
        IM_CHECK_NO_RET(githubBackend != jiraBackend);
        IM_CHECK_NO_RET(LiveBackendType(app) == "GitHub");
        IM_CHECK_NO_RET(!HasTicket(app->GetActiveTickets(), "SMAT-1"));
        IM_CHECK_NO_RET(app->GetActiveTickets().empty());

        // Phase 3 — switch back to Jira: the swap works in both directions and the
        // fixture rows return (CreateClient() re-serves the scripted fetch).
        SwitchTrackerTo(ctx, app, "Jira");
        IM_CHECK_NO_RET(LiveBackendType(app) == "Jira");
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return HasTicket(app->GetActiveTickets(), "SMAT-1"); }));
    };
}

static std::size_t IssueFetches(const std::shared_ptr<ITrackerBackend>& backend) {
    const auto* fake = dynamic_cast<const smatchet_tests::FakeTrackerClient*>(backend.get());
    return fake != nullptr ? fake->FetchIssuesCallCount() : 0;
}

// ---------------------------------------------------------------------------
// JiraSitePicker_SwitchesTheLiveSite
// Two Jira sites configured: the Views window shows the Domain picker, and choosing the
// second site makes it the live origin (session and saved config) and syncs from it.
// ---------------------------------------------------------------------------
static void RegisterJiraSitePickerSwitchesTheLiveSite(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "JiraDeterministic", "JiraSitePicker_SwitchesTheLiveSite");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureEnvSet()) {
            ctx->LogInfo("SKIP: SMATCHET_TEST_JIRA_BACKEND_FIXTURE not set — fixture backend absent");
            return;
        }
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const std::shared_ptr<ITrackerBackend> backend = app->BackendShared();
        if (dynamic_cast<smatchet_tests::FakeTrackerClient*>(backend.get()) == nullptr) {
            ctx->LogInfo("SKIP: the fixture backend did not start, and this case must not reach a real host");
            return;
        }
        const TrackerConfig cfgBefore = g_ui.cfg;
        const bool viewsBefore = g_ui.showViewsDashboard;
        const char* const firstSite = "first.invalid";
        const char* const secondSite = "second.invalid";

        g_ui.appUpdateModalOpen = false;
        g_ui.cfg.TrackerType = "Jira";
        g_ui.cfg.Domain = firstSite;
        g_ui.cfg.ActiveJiraDomain.clear();
        g_ui.cfg.JiraBackends.clear();
        smatchet::jira_backends::EnsureHydrated(g_ui.cfg);
        JiraBackendInstance second;
        second.Domain = secondSite;
        const bool added = smatchet::jira_backends::AddExtra(g_ui.cfg, second);
        IM_CHECK_NO_RET(added);

        g_ui.showViewsDashboard = true;
        g_ui.requestViewsDashboardFocus = true;
        const bool live = added && YieldUntil(ctx, [] {
                              const ImGuiWindow* win = ImGui::FindWindowByName("###SmatchetViewsDashboard");
                              return win != nullptr && win->Active;
                          });
        ctx->SetRef("###SmatchetViewsDashboard");
        const bool drawn = live && YieldUntil(ctx, [&] { return ctx->ItemExists("##ViewsJiraDomain"); });
        IM_CHECK_NO_RET(drawn);
        if (drawn) {
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !app->IsSyncPendingOrActive(); }));
            const std::shared_ptr<ITrackerBackend> oldBackend = app->BackendShared();
            const std::size_t fetchesBefore = IssueFetches(oldBackend);
            smatchet_tests::RequestedDomainLog::Reset();
            ctx->ItemClick("##ViewsJiraDomain");
            ctx->ItemClick((std::string("//$FOCUSED/") + secondSite).c_str());
            ctx->Yield(2);
            IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.ActiveJiraDomain.c_str(), secondSite);
            IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.Domain.c_str(), secondSite); // the live origin requests go to
            const TrackerConfig saved = ConfigManager::Load();
            IM_CHECK_STR_EQ_NO_RET(saved.ActiveJiraDomain.c_str(), secondSite);
            IM_CHECK_STR_EQ_NO_RET(saved.Domain.c_str(), secondSite);
            // The rows were loaded before the pick too, so only the requests show a sync. The field catalog is fetched
            // again as well, so count the issue fetches, and check that no request went to the old site.
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] {
                if (app->IsSyncPendingOrActive()) {
                    return false; // the worker still writes the count
                }
                const std::shared_ptr<ITrackerBackend> now = app->BackendShared();
                return IssueFetches(now) > (now == oldBackend ? fetchesBefore : 0);
            }));
            const std::vector<std::string> asked = smatchet_tests::RequestedDomainLog::Snapshot();
            IM_CHECK_NO_RET(std::find(asked.begin(), asked.end(), secondSite) != asked.end());
            IM_CHECK_NO_RET(std::find(asked.begin(), asked.end(), firstSite) == asked.end());
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !app->IsSyncPendingOrActive(); }));
            IM_CHECK_NO_RET(HasTicket(app->GetActiveTickets(), "SMAT-1"));
        }

        g_ui.showViewsDashboard = viewsBefore;
        g_ui.cfg = cfgBefore;
        ConfigManager::Save(g_ui.cfg);
        app->SyncWithBackend(&g_ui.cfg);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !app->IsSyncPendingOrActive(); }));
    };
}

extern "C" void SmatchetRegisterPreferencesTrackerSwitchTests(ImGuiTestEngine* engine) {
    RegisterJiraSitePickerSwitchesTheLiveSite(engine);
    RegisterTrackerSwitchSwapsBackend(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
