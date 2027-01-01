// toolbar_editor_scopes.test.cpp — bucket-E coverage for the two lists behind Customize Toolbar: the global toolbar and
// the active tracker's own buttons.
//
//   A. TrackerButtons_LoadOffTheUiThread  the editor opens at once and the tracker scope waits for its list, which is
//                                         read on a worker; the saved buttons then land in the editor.
//   B. Save_WritesBothScopes              an edit in each scope is saved by one Save, whichever scope is on screen.
//   C. BadArgsInOtherScope_KeepSaveOff    Save also waits for args in the edited scope that is not on screen.
//
// The editor is the real SmatchetToolbarUi modal, drawn from an instance of its own.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "../support/SavedViews.h"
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
    bool sawLoading = false;      // a frame was drawn while the tracker's list was still being read...
    std::string tipsWhileLoading; // ...with these global and tracker buttons
};
std::unique_ptr<EditorHost> g_host;

void SubmitHost(ImGuiTestContext*) {
    if (!g_host) {
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(700.0f, 560.0f), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::ToolbarScopesHost", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        g_host->toolbar.DrawEditorOnlyForTest(*g_host->app, g_host->cfg);
        if (!g_host->sawLoading && g_host->toolbar.EditorTrackerLoadingForTest()) {
            g_host->sawLoading = true;
            g_host->tipsWhileLoading = Tips(g_host->toolbar.EditorButtonsForTest()) + "|" +
                                       Tips(g_host->toolbar.EditorTrackerButtonsForTest());
        }
    }
    ImGui::End();
}

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 600) {
    for (int i = 0; i < maxFrames; ++i) {
        if (pred()) {
            return true;
        }
        ctx->Yield();
    }
    return pred();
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
        return smatchet_tests::StoreViewsFile(disk);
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
        // The posted completions hold a pointer to the toolbar, so its reads must have landed before it goes.
        YieldUntil(ctx_, [] { return !g_host->toolbar.EditorTrackerLoadingForTest(); });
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
    // Opens the editor and waits for the tracker's list.
    bool OpenLoaded() {
        g_host->toolbar.OpenEditor();
        ctx_->Yield(3);
        ctx_->SetRef((std::string("//") + TitleRef()).c_str());
        return YieldUntil(ctx_, [] { return !g_host->toolbar.EditorTrackerLoadingForTest(); });
    }

  private:
    ImGuiTestContext* ctx_;
    std::string key_;
    std::vector<ToolbarButton> savedButtons_;
    ToolbarConfig savedToolbar_;
};

void CheckTrackerLoad(ImGuiTestContext* ctx) {
    HostScope host(ctx);
    if (!host.Ready()) {
        return;
    }
    SmatchetToolbarUi& toolbar = g_host->toolbar;
    toolbar.OpenEditor();
    // Judged in the frame that opens the editor: it only starts the read, and the result is posted to a later frame.
    IM_CHECK(YieldUntil(ctx, [&] { return !toolbar.EditorButtonsForTest().empty(); }, 5));
    IM_CHECK(g_host->sawLoading);
    IM_CHECK_STR_EQ(g_host->tipsWhileLoading.c_str(), "G|"); // the global list is there meanwhile

    IM_CHECK(YieldUntil(ctx, [&] { return !toolbar.EditorTrackerLoadingForTest(); }));
    IM_CHECK_STR_EQ(Tips(toolbar.EditorTrackerButtonsForTest()).c_str(), "T");
}

void CheckSaveBoth(ImGuiTestContext* ctx) {
    HostScope host(ctx);
    if (!host.Ready()) {
        return;
    }
    IM_CHECK(host.OpenLoaded());
    ctx->ItemClick("**/Duplicate"); // global: G -> GG
    IM_CHECK_STR_EQ(Tips(g_host->toolbar.EditorButtonsForTest()).c_str(), "GG");
    g_host->toolbar.EditorTrackerButtonsForTest().push_back(CommandButton("U")); // tracker: T -> TU, not on screen
    ctx->Yield(2);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
    ctx->Yield(2);
    IM_CHECK_STR_EQ(Tips(g_host->cfg.Toolbar.Buttons).c_str(), "GG");
    std::string onDisk;
    for (int i = 0; i < 100 && onDisk != "TU"; ++i) { // the write runs on a worker of its own
        onDisk = TrackerTipsOnDisk(ctx, g_host->trackerKey);
        ctx->Yield(2);
    }
    IM_CHECK_STR_EQ(onDisk.c_str(), "TU");
}

void CheckBadArgsOtherScope(ImGuiTestContext* ctx) {
    HostScope host(ctx);
    if (!host.Ready()) {
        return;
    }
    IM_CHECK(host.OpenLoaded());
    ToolbarButton bad = CommandButton("B");
    bad.ArgsJson = "{not json";
    g_host->toolbar.EditorTrackerButtonsForTest().push_back(bad);
    ctx->ItemClick("**/Duplicate"); // the global list alone could be saved
    ctx->Yield(2);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
    ctx->Yield(3);
    IM_CHECK_STR_EQ(Tips(g_host->cfg.Toolbar.Buttons).c_str(), "G"); // nothing was written...
    const ImGuiWindow* modal = ImGui::FindWindowByName(TitleRef());
    IM_CHECK(modal != nullptr && modal->WasActive); // ...and the editor is still open
    IM_CHECK_STR_EQ(TrackerTipsOnDisk(ctx, g_host->trackerKey).c_str(), "T");
}

} // namespace

extern "C" void SmatchetRegisterToolbarEditorScopesTests(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ToolbarEditorScopes", "TrackerButtons_LoadOffTheUiThread");
    t->GuiFunc = SubmitHost;
    t->TestFunc = CheckTrackerLoad;
    t = IM_REGISTER_TEST(engine, "ToolbarEditorScopes", "Save_WritesBothScopes");
    t->GuiFunc = SubmitHost;
    t->TestFunc = CheckSaveBoth;
    t = IM_REGISTER_TEST(engine, "ToolbarEditorScopes", "BadArgsInOtherScope_KeepSaveOff");
    t->GuiFunc = SubmitHost;
    t->TestFunc = CheckBadArgsOtherScope;
}

#endif // SMATCHET_BUILD_UI_TESTS
