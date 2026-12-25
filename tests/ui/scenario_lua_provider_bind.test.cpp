// scenario_lua_provider_bind.test.cpp — bucket-E tests for the scenario hook that binds a Lua
// function as a grid cell provider (AppController::ScenarioRegisterLuaCachedProvider), against the
// live AppController and its real main Lua state. They live here because the hook is compiled only
// with Lua automation on, in a TU that needs ImGui, which the doctest targets do not link.
//
// The name cases register and unregister without yielding, so no frame is drawn with the probe
// provider bound; the render case yields on purpose.

#if defined(SMATCHET_BUILD_UI_TESTS) && defined(SMATCHET_WITH_LUA_AUTOMATION)

#include "AppController.h"
#include "CachedTicketTypes.h"
#include "Config/ConfigManager.h"
#include "EnvUtil.h"

#include "imgui.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <ghc/filesystem.hpp>

#include <chrono>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

// Defined in Source/Core/src/Commands/Scenarios/UiTestScenario.cpp; the live AppController.
AppController* SmatchetActiveUiTestAppController();

namespace {

const char* const kField = "summary";
constexpr int kRenderedCells = 64;

// Lua type name of a global as a script sees it ("function", "nil", ...); empty when the snippet failed.
std::string LuaTypeOf(AppController& app, const std::string& name) {
    std::string err;
    std::string summary;
    return app.ExecuteLuaConsoleSnippet("return type(" + name + ")", err, summary) ? summary : std::string();
}

// A probe script on disk for one case, with the folder when this created it. Nothing approved its bytes,
// so the consent gate refuses it wherever the hook finds it.
class ScopedProbeScript {
  public:
    explicit ScopedProbeScript(const ghc::filesystem::path& path) : path_(path) {
        std::error_code ec;
        createdDir_ = ghc::filesystem::create_directory(path_.parent_path(), ec);
        std::ofstream out(path_.string(), std::ios::binary | std::ios::trunc);
        out << "-- " << std::chrono::system_clock::now().time_since_epoch().count() << "\n"
            << "function render_ui_test_probe() return true end\n";
        written_ = out.good();
    }
    ~ScopedProbeScript() {
        std::error_code ec;
        ghc::filesystem::remove(path_, ec);
        if (createdDir_) {
            ghc::filesystem::remove(path_.parent_path(), ec); // only when empty
        }
    }
    ScopedProbeScript(const ScopedProbeScript&) = delete;
    ScopedProbeScript& operator=(const ScopedProbeScript&) = delete;
    bool Written() const { return written_; }

  private:
    ghc::filesystem::path path_;
    bool createdDir_ = false;
    bool written_ = false;
};

// The name of the probe script. It is new for every run, so a probe never replaces or deletes a file it did
// not create, and one left by a killed run cannot lend this run its approval.
const std::string& ProbeScriptName() {
    static const std::string name = "smatchet_ui_test_probe_" +
                                    std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) +
                                    ".lua";
    return name;
}

// Binds the probe's function with the probe as the extra script; returns the error text.
std::string RegisterProbe(AppController& app, bool& outBound) {
    std::string err;
    const std::vector<std::string> extraScripts = {ProbeScriptName()};
    outBound = app.ScenarioRegisterLuaCachedProvider(kField, "render_ui_test_probe", extraScripts, err);
    app.ScenarioUnregisterLuaCachedProvider(kField);
    app.ConsumeScriptingWindowRequest(); // a consent refusal asks for the Scripting window; later tests must not get it
    return err;
}

struct RenderState {
    AppController* app = nullptr;
    bool armed = false;
    int calls = 0;
    int handled = 0;
};
RenderState g_renderState;

void RegisterNameCase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ScenarioLuaProvider", "StandardLibraryNameIsRefused");
    t->TestFunc = [](ImGuiTestContext*) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);

        // The name is a command argument: only cell-renderer names pass, never any other global.
        std::string err = "stale";
        const bool bound = app->ScenarioRegisterLuaCachedProvider(kField, "dofile", err);
        app->ScenarioUnregisterLuaCachedProvider(kField);
        IM_CHECK(!bound);
        IM_CHECK(err.find("must start with \"render_\"") != std::string::npos);
    };
}

void RegisterMissingNameCase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ScenarioLuaProvider", "UndefinedRenderNameIsRefused");
    t->TestFunc = [](ImGuiTestContext*) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);

        std::string err;
        const bool bound = app->ScenarioRegisterLuaCachedProvider(kField, "render_not_defined_anywhere", err);
        app->ScenarioUnregisterLuaCachedProvider(kField);
        IM_CHECK(!bound);
        IM_CHECK(err.find("not found or not callable") != std::string::npos);
    };
}

void RegisterConsentCase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ScenarioLuaProvider", "UnapprovedScriptIsRefused");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);

        const ScopedProbeScript probe(ghc::filesystem::u8path(app->ResolveLuaScriptPath(ProbeScriptName())));
        IM_CHECK(probe.Written());
        // The settings themselves, not the product's verdict: a gate that wrongly approves must fail this case.
        if (!ConfigManager::Load().LuaScriptConsentEnforced ||
            !smatchet::env::ReadVar("SMATCHET_LUA_CONSENT").empty()) {
            ctx->LogWarning("SKIP: script approval is turned off in the config, or SMATCHET_LUA_CONSENT is set");
            return;
        }
        bool bound = true;
        const std::string err = RegisterProbe(*app, bound);
        IM_CHECK(!bound);
        IM_CHECK(err.find("is not approved") != std::string::npos);
        IM_CHECK(err.find(ProbeScriptName()) != std::string::npos);
    };
}

void RegisterWorkingDirectoryCase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ScenarioLuaProvider", "WorkingDirectoryScriptIsIgnored");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);

        const ScopedProbeScript probe(ghc::filesystem::path("Scripts") / ProbeScriptName());
        IM_CHECK(probe.Written());
        std::error_code ec;
        if (ghc::filesystem::exists(ghc::filesystem::u8path(app->ResolveLuaScriptPath(ProbeScriptName())), ec)) {
            ctx->LogWarning("SKIP: the working directory's Scripts folder is the configured scripts root");
            return;
        }
        bool bound = true;
        const std::string err = RegisterProbe(*app, bound);
        IM_CHECK(!bound);
        // Only the configured scripts root is searched: the probe is not even looked at.
        IM_CHECK(err.find("not found or not callable") != std::string::npos);
        IM_CHECK(err.find(ProbeScriptName()) == std::string::npos);
    };
}

void RegisterFuzzProviderCase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ScenarioLuaProvider", "FuzzProviderAutoLoadsAndRenders");
    t->UserData = &g_renderState;

    // The provider records and replays inside a real ImGui frame, as a grid cell does.
    t->GuiFunc = [](ImGuiTestContext* ctx) {
        auto* s = static_cast<RenderState*>(ctx->Test->UserData);
        if (!s->armed) {
            return;
        }
        s->armed = false;
        ImGui::Begin("##scenario_lua_provider_bind", nullptr, ImGuiWindowFlags_NoSavedSettings);
        for (int i = 0; i < kRenderedCells; ++i) {
            CachedTicket ticket;
            ticket.id = "LUAPROBE-" + std::to_string(i);
            ImGui::PushID(i);
            ++s->calls;
            if (s->app->TryRenderCachedLuaField(kField, ticket, "raw", 120.0f, nullptr, /*allowEdits=*/false)) {
                ++s->handled;
            }
            ImGui::PopID();
        }
        ImGui::End();
    };

    t->TestFunc = [](ImGuiTestContext* ctx) {
        auto* s = static_cast<RenderState*>(ctx->Test->UserData);
        *s = RenderState();
        s->app = SmatchetActiveUiTestAppController();
        IM_CHECK(s->app != nullptr);

        // The arguments the lua-recorder-fuzz scenario passes by default.
        std::string err;
        const std::vector<std::string> extraScripts = {"LuaRecorderFuzz.lua"};
        const bool bound = s->app->ScenarioRegisterLuaCachedProvider(kField, "render_fuzz_cell", extraScripts, err);
        if (!bound) {
            ctx->LogError("register failed: %s", err.c_str());
        }
        if (bound) {
            s->armed = true;
            ctx->Yield(2);
        }
        s->app->ScenarioUnregisterLuaCachedProvider(kField);
        IM_CHECK(bound);
        IM_CHECK_EQ(s->calls, kRenderedCells);
        IM_CHECK_EQ(s->handled, kRenderedCells);

        // The script ran in a sandbox, so its functions are not left behind as globals.
        IM_CHECK_STR_EQ(LuaTypeOf(*s->app, "render_fuzz_cell").c_str(), "nil");
    };
}

} // namespace

extern "C" void SmatchetRegisterScenarioLuaProviderBindTests(ImGuiTestEngine* engine) {
    RegisterNameCase(engine);
    RegisterMissingNameCase(engine);
    RegisterConsentCase(engine);
    RegisterWorkingDirectoryCase(engine);
    RegisterFuzzProviderCase(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS && SMATCHET_WITH_LUA_AUTOMATION
