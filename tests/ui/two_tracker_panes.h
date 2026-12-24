// two_tracker_panes.h — a second grid pane on another tracker, for bucket-E tests on the Jira fixture boot.
//
// The fixture's factory (tests/support/ScriptedTrackerBackendFactory.h) answers "Jira" with the scripted backend and
// any other kind with a bare FakeTrackerClient of that kind: no rows, no issue transitions, no field catalog. So a
// pane asked for on "GitHub" is live and offline-safe; it only needs credentials that look complete.
//
// Focusing the pane makes GitHub the app's tracker, as it does for a user. Close() hands focus back to the first pane
// and waits until the app is on that pane's tracker again.
#pragma once

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "ConfigManager.h"
#include "FakeTrackerClient.h"
#include "GridPane.h"
#include "GridPaneEvictionPolicy.h" // SetHiddenPaneGraceForTest
#include "ITrackerBackend.h"
#include "SmatchetUiSession.h"

#include "imgui_te_context.h"

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>

extern UiDrawSession g_ui;

namespace two_tracker {

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 600) {
    for (int i = 0; i < maxFrames; ++i) {
        if (pred()) {
            return true;
        }
        ctx->Yield();
    }
    return pred();
}

// Shortens the time a hidden pane keeps its live context, for one scope.
struct ScopedHiddenPaneGrace {
    explicit ScopedHiddenPaneGrace(int ms) { smatchet::SetHiddenPaneGraceForTest(std::chrono::milliseconds(ms)); }
    ~ScopedHiddenPaneGrace() { smatchet::SetHiddenPaneGraceForTest(std::chrono::milliseconds(0)); }
    ScopedHiddenPaneGrace(const ScopedHiddenPaneGrace&) = delete;
    ScopedHiddenPaneGrace& operator=(const ScopedHiddenPaneGrace&) = delete;
};

// Waits until no closed pane has a live context left. A new pane on a closed pane's id drops that pane's rows and sync
// state, but keeps its client and field catalog until the context is retired: another case's scripted answers.
inline bool RetireClosedPanes(ImGuiTestContext* ctx, AppController& app) {
    const ScopedHiddenPaneGrace grace(1);
    return YieldUntil(ctx, [&app] {
        for (int n = 2; n < 10; ++n) {
            const std::string id = "pane-" + std::to_string(n);
            if (FindGridPaneById(g_ui.gridPanes, id) == nullptr && app.GetPaneCatalogFetchStatus(id).CanRetry) {
                return false;
            }
        }
        return true;
    });
}

class GitHubPane {
  public:
    GitHubPane() = default;
    GitHubPane(const GitHubPane&) = delete;
    GitHubPane& operator=(const GitHubPane&) = delete;

    // Opens the pane beside the focused one and waits until it is drawn, focused and synced. Call Close() after it,
    // also when it returns false.
    bool Open(ImGuiTestContext* ctx, AppController& app) {
        pat_ = g_ui.cfg.GitHubPat;
        owner_ = g_ui.cfg.GitHubOwner;
        repo_ = g_ui.cfg.GitHubRepo;
        homeId_ = g_ui.focusedPaneId;
        homeTracker_ = g_ui.cfg.TrackerType;
        g_ui.cfg.GitHubPat = "ui-test-token";
        g_ui.cfg.GitHubOwner = "ui-test-owner";
        g_ui.cfg.GitHubRepo = "ui-test-repo";
        opened_ = true;
        if (!RetireClosedPanes(ctx, app)) {
            return false;
        }

        const std::size_t before = g_ui.gridPanes.size();
        g_ui.paneAddRequest.sourceId = homeId_;
        g_ui.paneAddRequest.targetBackendKey = "GitHub";
        g_ui.paneAddRequest.targetViewId.clear();
        if (!YieldUntil(ctx, [before] { return g_ui.gridPanes.size() == before + 1; })) {
            return false;
        }
        id_ = g_ui.gridPanes.back().id;
        const bool ready = YieldUntil(ctx, [this, &app] {
            const GridPane* pane = FindGridPaneById(g_ui.gridPanes, id_);
            return pane != nullptr && pane->backendKey == "GitHub" && !pane->cachedWindowName.empty() &&
                   pane->selectTabFrames == 0 && g_ui.focusedPaneId == id_ && g_ui.cfg.TrackerType == "GitHub" &&
                   FocusedGitHubClient(app) != nullptr && !app.IsSyncPendingOrActive();
        });
        backend_ = ready ? FocusedGitHubClient(app) : nullptr;
        return Client() != nullptr;
    }

    // The bare client refuses the field catalog, and an error of the focused tracker makes the cells of every pane
    // read-only. Scripts `catalog` (by default `status` and `summary`) and waits until the error is gone. Call it while
    // the pane is focused.
    bool LoadCatalog(ImGuiTestContext* ctx, AppController& app,
                     const TrackerFieldCatalogResult& catalog = StatusAndSummary()) {
        const auto idle = [this, &app] {
            return !g_ui.fieldCatalogLoading && !g_ui.triggerCatalogRefetch &&
                   !app.GetPaneCatalogFetchStatus(id_).InFlight;
        };
        if (!YieldUntil(ctx, idle)) {
            return false; // a worker may be reading the client's scripted answer
        }
        if (Client() == nullptr || g_ui.focusedPaneId != id_) {
            return false;
        }
        Client()->SetFieldCatalogResult(catalog);
        g_ui.triggerCatalogRefetch = true;
        return YieldUntil(ctx, [this, &app, idle] {
            return idle() && app.IsPaneFieldCatalogPopulated(id_) &&
                   app.GetTrackerConnectivityBannerForUi(nullptr).Kind != TrackerConnectivityBannerForUi::Level::Error;
        });
    }

    // Closes the pane and puts the first pane, its tracker and the configuration back.
    bool Close(ImGuiTestContext* ctx, AppController& app) {
        if (!opened_) {
            return true;
        }
        opened_ = false;
        if (GridPane* pane = FindGridPaneById(g_ui.gridPanes, id_)) {
            pane->open = false;
        }
        const bool home = YieldUntil(ctx, [this] {
            return FindGridPaneById(g_ui.gridPanes, id_) == nullptr && g_ui.focusedPaneId == homeId_ &&
                   g_ui.cfg.TrackerType == homeTracker_;
        });
        g_ui.cfg.GitHubPat = pat_;
        g_ui.cfg.GitHubOwner = owner_;
        g_ui.cfg.GitHubRepo = repo_;
        ConfigManager::Save(g_ui.cfg);
        const bool quiet = YieldUntil(ctx, [&app] { return !app.IsSyncPendingOrActive(); });
        return RetireClosedPanes(ctx, app) && quiet && home; // a later "+" pane must not start with this one's context
    }

    // Makes this pane the focused one while another window keeps the keyboard: a click would close the popup or combo
    // under test. Call it on every frame (from GuiFunc); the host otherwise follows the keyboard after two frames.
    void HoldFocusThisFrame() const {
        if (g_ui.focusedPaneId != id_) {
            g_ui.focusedPaneId = id_;
            g_ui.gridPaneFocusReassigned = true;
        }
        g_ui.lastPaneFocusReport.clear();
    }

    const std::string& Id() const { return id_; }
    /// The pane's own client, null before Open() succeeded.
    smatchet_tests::FakeTrackerClient* Client() const {
        return dynamic_cast<smatchet_tests::FakeTrackerClient*>(backend_.get());
    }
    std::string WindowName() const {
        const GridPane* pane = FindGridPaneById(g_ui.gridPanes, id_);
        return pane != nullptr ? pane->cachedWindowName : std::string();
    }

    static TrackerFieldCatalogResult StatusAndSummary() {
        TrackerFieldCatalogResult catalog;
        for (const char* name : {"status", "summary"}) {
            TrackerField field;
            field.Id = name;
            field.Name = name;
            catalog.Fields.push_back(field);
        }
        return catalog;
    }

  private:
    // The focused pane's client, once it is the GitHub one. A new pane has no client until the worker of its first sync
    // has read the views, and no sync is pending meanwhile; before the pane has a context, the first pane answers.
    static std::shared_ptr<ITrackerBackend> FocusedGitHubClient(const AppController& app) {
        std::shared_ptr<ITrackerBackend> backend = app.BackendShared();
        const bool gitHub = backend != nullptr && backend->Connectivity().GetTrackerType() == "GitHub";
        return gitHub ? backend : nullptr;
    }

    std::string id_;
    std::string homeId_;
    std::string homeTracker_;
    std::string pat_;
    std::string owner_;
    std::string repo_;
    std::shared_ptr<ITrackerBackend> backend_;
    bool opened_ = false;
};

} // namespace two_tracker

#endif // SMATCHET_BUILD_UI_TESTS
