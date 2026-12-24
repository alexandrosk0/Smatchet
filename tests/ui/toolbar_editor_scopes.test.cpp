// toolbar_editor_scopes.test.cpp — bucket-E coverage for the two lists behind Customize Toolbar: the global toolbar and
// the active tracker's own buttons.
//
//   TrackerEdit_LostWhenTheScopeChanges  a save writes only the scope on screen, so the edit of the other one is lost.
//
// The editor is the real SmatchetToolbarUi modal, drawn from an instance of its own.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "ConfigManager.h"
#include "ITrackerConnectivity.h"
#include "SmatchetLocalization.h"
#include "Ui/SmatchetToolbarUi.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

std::string Tips(const std::vector<ToolbarButton>& buttons) {
    std::string out;
    for (const ToolbarButton& b : buttons) {
        out += b.Tooltip;
    }
    return out;
}

struct EditorHost {
    SmatchetToolbarUi toolbar;
    TrackerConfig cfg;
    AppController* app = nullptr;
    std::string trackerKey;
};
std::unique_ptr<EditorHost> g_host;

void SubmitHost(ImGuiTestContext*) {
    if (!g_host) {
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(700.0f, 560.0f), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::ToolbarScopesHost", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        g_host->toolbar.DrawEditorOnlyForTest(*g_host->app, g_host->cfg);
    }
    ImGui::End();
}

// The file work of the test itself, off the UI thread like the app's.
template <typename Fn> auto OnWorker(ImGuiTestContext* ctx, Fn fn) -> decltype(fn()) {
    auto done = std::async(std::launch::async, fn);
    while (done.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        ctx->Yield();
    }
    return done.get();
}

ToolbarButton CommandButton(const char* tooltip) {
    ToolbarButton b;
    b.Kind = ToolbarButtonKind::Command;
    b.CommandId = "app.about.open";
    b.Tooltip = tooltip;
    return b;
}

std::string TrackerTipsOnDisk(ImGuiTestContext* ctx, const std::string& key) {
    return OnWorker(ctx, [key] {
        const PersistentViewsFile disk = ConfigManager::LoadPersistentViewsFromDisk();
        const auto it = disk.Backends.find(key);
        return it == disk.Backends.end() ? std::string() : Tips(it->second.ToolbarAppend);
    });
}

void StoreTrackerButtons(ImGuiTestContext* ctx, const std::string& key, const std::vector<ToolbarButton>& buttons) {
    OnWorker(ctx, [key, buttons] {
        PersistentViewsFile disk = ConfigManager::LoadPersistentViewsFromDisk();
        disk.Backends[key].ToolbarAppend = buttons;
        return ConfigManager::SavePersistentViewsToDisk(disk);
    });
}

const char* TitleRef() {
    return SmatchetLocalization::WindowTitle("toolbar.editor.title", "Customize Toolbar", "SmatchetToolbarEditor");
}

// Global list "G", tracker list "T". Null when the app has no tracker (logged).
class HostScope {
  public:
    explicit HostScope(ImGuiTestContext* ctx) : ctx_(ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        const ITrackerBackend* backend = app != nullptr ? app->GetTrackerBackend() : nullptr;
        if (backend == nullptr) {
            IM_ERRORF("%s", "no app or no tracker backend: these cases need both");
            return;
        }
        key_ = ConfigManager::NormalizeViewsBackendKey(backend->Connectivity().GetTrackerType());
        const PersistentViewsFile before = OnWorker(ctx, [] { return ConfigManager::LoadPersistentViewsFromDisk(); });
        const auto it = before.Backends.find(key_);
        if (it != before.Backends.end()) {
            savedButtons_ = it->second.ToolbarAppend;
        }
        StoreTrackerButtons(ctx, key_, {CommandButton("T")});
        g_host = std::make_unique<EditorHost>();
        g_host->app = app;
        g_host->trackerKey = key_;
        g_host->cfg = ConfigManager::Load(); // Save writes this whole image
        savedToolbar_ = g_host->cfg.Toolbar;
        g_host->cfg.Toolbar.Buttons = {CommandButton("G")};
    }
    ~HostScope() {
        if (!g_host) {
            return;
        }
        ImGui::ClosePopupsOverWindow(nullptr, false);
        ctx_->Yield(2);
        ctx_->Yield(5);
        const ToolbarConfig toolbar = savedToolbar_;
        OnWorker(ctx_, [toolbar] {
            return ConfigManager::Update([toolbar](TrackerConfig& cfg) { cfg.Toolbar = toolbar; }).Toolbar.Visible;
        });
        StoreTrackerButtons(ctx_, key_, savedButtons_);
        g_host.reset();
    }
    HostScope(const HostScope&) = delete;
    HostScope& operator=(const HostScope&) = delete;

    bool Ready() const { return g_host != nullptr; }
    void Open() {
        g_host->toolbar.OpenEditor();
        ctx_->Yield(3);
        ctx_->SetRef((std::string("//") + TitleRef()).c_str());
    }

  private:
    ImGuiTestContext* ctx_;
    std::string key_;
    std::vector<ToolbarButton> savedButtons_;
    ToolbarConfig savedToolbar_;
};

void CheckTrackerEditLost(ImGuiTestContext* ctx) {
    HostScope host(ctx);
    if (!host.Ready()) {
        return;
    }
    host.Open();
    IM_CHECK_STR_EQ(Tips(g_host->toolbar.EditorButtonsForTest()).c_str(), "G");
    const std::string type = g_host->app->GetTrackerBackend()->Connectivity().GetTrackerType();
    ctx->ItemClick(("**/Current tracker: " + type + "##scopeTracker").c_str());
    ctx->ItemClick("**/Duplicate"); // tracker: T -> TT
    ctx->ItemClick("**/Global");
    ctx->ItemClick("**/Duplicate"); // global: G -> GG
    IM_CHECK_STR_EQ(Tips(g_host->toolbar.EditorButtonsForTest()).c_str(), "GG");
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
    ctx->Yield(10);
    IM_CHECK_STR_EQ(Tips(g_host->cfg.Toolbar.Buttons).c_str(), "GG");
    IM_CHECK_STR_EQ(TrackerTipsOnDisk(ctx, g_host->trackerKey).c_str(), "T"); // today the tracker's edit is dropped
}

} // namespace

extern "C" void SmatchetRegisterToolbarEditorScopesTests(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ToolbarEditorScopes", "TrackerEdit_LostWhenTheScopeChanges");
    t->GuiFunc = SubmitHost;
    t->TestFunc = CheckTrackerEditLost;
}

#endif // SMATCHET_BUILD_UI_TESTS
