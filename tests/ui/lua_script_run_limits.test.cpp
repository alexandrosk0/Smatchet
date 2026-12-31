// lua_script_run_limits.test.cpp — bucket-E tests for how the host loads and limits Lua: the console, the
// MCP snippet and script runs, the automation jobs, and the setup scripts replayed on a fresh state. They run against
// the live AppController because these entry points sit in TUs that need ImGui, which the doctest targets do not link.
// The limit itself is covered by tests/Lua/LuaTimeout.test.cpp.
//
// Registered late: a setup script stays on the active list until the app exits, so the setup cases
// would add their errors to every later test that builds a fresh Lua state.

#if defined(SMATCHET_BUILD_UI_TESTS) && defined(SMATCHET_WITH_LUA_AUTOMATION)

// <limits> + <cstdint> before sol/sol.hpp: see LuaHookGuard.h.
#include <limits>
#include <cstdint>

#include <sol/sol.hpp>

#include "AppController.h"
#include "CachedTicketTypes.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "ConfigManager.h"
#include "LuaScriptConsent.h"
#include "Persistence/FieldEditAuditSource.h"

#include "imgui.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"
#include "ui_test_skip.h"

#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <system_error>
#include <vector>

// Defined in Source/Core/src/Commands/Scenarios/UiTestScenario.cpp; the live AppController.
AppController* SmatchetActiveUiTestAppController();

namespace {

/// Part of Lua's own error for a chunk that is not source text.
const char* const kBinaryRefused = "attempt to load a binary chunk";

/// `source` as a precompiled chunk, made on a state of its own; empty on failure.
std::string PrecompiledChunk(const std::string& source) {
    sol::state maker;
    maker.open_libraries(sol::lib::base, sol::lib::string);
    maker["source"] = source;
    const sol::protected_function_result res =
        maker.safe_script("return string.dump(load(source))", sol::script_pass_on_error);
    return res.valid() ? res.get<std::string>() : std::string();
}

/// A suffix no other run uses, in this process or another one: the scripts folder belongs to the executable,
/// not to the user data folder, and a registered tool or setup script stays until the app exits.
std::string UniqueStamp() {
    static const std::string process = std::to_string(std::random_device{}());
    static int count = 0; // tests run on the UI thread only
    return process + "_" + std::to_string(++count);
}

std::string UniqueScriptName(const std::string& stem) { return stem + "_" + UniqueStamp() + ".lua"; }

enum class ApprovedBy {
    User,           ///< through the approve call
    EarlierVersion, ///< already in the config: older versions approved precompiled chunks, this one does not
};

/// A script in the scripts folder, approved as written; revoked and deleted on destruction.
class ScopedApprovedScript {
  public:
    ScopedApprovedScript(AppController& app, const std::string& name, const std::string& bytes,
                         ApprovedBy by = ApprovedBy::User)
        : app_(app), name_(name), path_(ghc::filesystem::u8path(app.ResolveLuaScriptPath(name))) {
        std::error_code ec;
        createdDir_ = ghc::filesystem::create_directory(path_.parent_path(), ec);
        {
            std::ofstream out(path_.string(), std::ios::binary | std::ios::trunc);
            out << bytes;
        }
        approved_ = app_.ApproveLuaScript(name_).has_value();
        if (by == ApprovedBy::EarlierVersion) {
            const std::string resolved = app_.ResolveLuaScriptPath(name_);
            const std::string sha = smatchet::lua_consent::FingerprintLuaScript(bytes);
            bool stored = false;
            ConfigManager::Update(
                [&](TrackerConfig& cfg) {
                    cfg.ApprovedLuaScripts = smatchet::lua_consent::WithApproval(cfg.ApprovedLuaScripts, resolved, sha);
                    cfg.LuaScriptConsentInitialized = true;
                },
                &stored);
            approved_ = !approved_ && stored; // the approve call itself must refuse the chunk
        }
    }
    ~ScopedApprovedScript() {
        app_.RevokeLuaScript(name_);
        std::error_code ec;
        ghc::filesystem::remove(path_, ec);
        if (createdDir_) {
            ghc::filesystem::remove(path_.parent_path(), ec); // only when empty
        }
    }
    ScopedApprovedScript(const ScopedApprovedScript&) = delete;
    ScopedApprovedScript& operator=(const ScopedApprovedScript&) = delete;
    bool Approved() const { return approved_; }

  private:
    AppController& app_;
    std::string name_;
    ghc::filesystem::path path_;
    bool createdDir_ = false;
    bool approved_ = false;
};

/// The automation log, which gets the scripts' log_info lines and every Lua error. A sink cannot be taken
/// out again, so there is one, added on first use and owned by the app from then on.
class AutomationLog {
  public:
    static AutomationLog& Of(AppController& app) {
        static const std::shared_ptr<AutomationLog> log = [&app]() {
            const std::shared_ptr<AutomationLog> created = std::make_shared<AutomationLog>();
            app.AddAutomationLogSink([created](const std::string& line) {
                std::lock_guard<std::mutex> lock(created->mutex_);
                created->lines_.push_back(line);
            });
            return created;
        }();
        return *log;
    }
    void Clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        lines_.clear();
    }
    int Count(const std::string& text) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return static_cast<int>(std::count_if(lines_.begin(), lines_.end(), [&text](const std::string& line) {
            return line.find(text) != std::string::npos;
        }));
    }
    /// Lets the app run until `lines` lines with `text` have arrived, for `seconds` at most.
    bool WaitFor(ImGuiTestContext* ctx, const std::string& text, int seconds = 5, int lines = 1) const {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        while (Count(text) < lines) {
            if (std::chrono::steady_clock::now() > deadline) {
                return false;
            }
            ctx->Yield();
        }
        return true;
    }

  private:
    mutable std::mutex mutex_;
    std::vector<std::string> lines_;
};

void RegisterPrecompiledTextCase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaRunLimits", "PrecompiledSnippet");
    t->TestFunc = [](ImGuiTestContext*) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const std::string chunk = PrecompiledChunk("return 'ran'");
        IM_CHECK(!chunk.empty());

        std::string err;
        std::string summary;
        IM_CHECK(!app->ExecuteLuaConsoleSnippet(chunk, err, summary));
        IM_CHECK(err.find(kBinaryRefused) != std::string::npos);

        const std::string ret = app->ExecuteLuaSnippetForMcp(chunk, nlohmann::json::object(), err);
        IM_CHECK_STR_EQ(ret.c_str(), "");
        IM_CHECK(err.find(kBinaryRefused) != std::string::npos);
        app->ConsumeScriptingWindowRequest();
    };
}

void RegisterPrecompiledFileCase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaRunLimits", "PrecompiledScriptFile");
    t->TestFunc = [](ImGuiTestContext*) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const std::string kName = UniqueScriptName("smatchet_ui_test_precompiled");
        const ScopedApprovedScript script(*app, kName, PrecompiledChunk("return 'ran'"), ApprovedBy::EarlierVersion);
        IM_CHECK(script.Approved());

        std::string err;
        const std::string ret = app->ExecuteLuaScriptForMcp(kName, nlohmann::json::object(), err);
        IM_CHECK_STR_EQ(ret.c_str(), "");
        IM_CHECK(err.find(kBinaryRefused) != std::string::npos);
    };
}

void RegisterPrecompiledJobCase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaRunLimits", "PrecompiledAutomationScript");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        AutomationLog& log = AutomationLog::Of(*app);
        log.Clear();

        const std::string kFlat = UniqueScriptName("smatchet_ui_test_precompiled_flat");
        const ScopedApprovedScript flat(*app, kFlat, PrecompiledChunk("log_info('flat probe ran')"),
                                        ApprovedBy::EarlierVersion);
        IM_CHECK(flat.Approved());
        app->RunFlatScriptAsync(kFlat);
        IM_CHECK(log.WaitFor(ctx, kBinaryRefused));
        IM_CHECK_EQ(log.Count("flat probe ran"), 0);
        log.Clear();

        const std::string kAuto = UniqueScriptName("smatchet_ui_test_precompiled_auto");
        const ScopedApprovedScript perTicket(
            *app, kAuto, PrecompiledChunk("log_info('auto probe ran') function process_ticket() end"),
            ApprovedBy::EarlierVersion);
        IM_CHECK(perTicket.Approved());
        app->RunAutoScript(kAuto, {});
        IM_CHECK(log.WaitFor(ctx, kBinaryRefused));
        IM_CHECK_EQ(log.Count("auto probe ran"), 0);
        app->ConsumeScriptingWindowRequest();
    };
}

void RegisterCaughtJobLimitCase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaRunLimits", "AutomationScriptCatchesItsLimit");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        AutomationLog& log = AutomationLog::Of(*app);
        log.Clear();

        const std::string kName = UniqueScriptName("smatchet_ui_test_caught_limit");
        const ScopedApprovedScript script(*app, kName,
                                          "local _, err = pcall(function() while true do end end)\n"
                                          "log_info('caught probe: ' .. tostring(err))\n"
                                          "log_info('caught probe outlasted its limit')\n");
        IM_CHECK(script.Approved());
        app->RunFlatScriptAsync(kName);
        // A job may run 500 million instructions, which takes seconds in an unoptimized build.
        IM_CHECK(log.WaitFor(ctx, "instruction budget exceeded", 60));
        // Reported by the host as the job's error, not by the script, which never gets to go on.
        IM_CHECK_EQ(log.Count("[LUA run]"), 1);
        IM_CHECK_EQ(log.Count("caught probe"), 0);
        app->ConsumeScriptingWindowRequest();
    };
}

void RegisterCaughtJobWorkLimitCase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaRunLimits", "AutomationScriptCatchesItsWorkLimit");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        AutomationLog& log = AutomationLog::Of(*app);
        log.Clear();

        // One library call that would not come back: a pattern that retries without end. It runs no Lua
        // instructions, so only the job's work limit can stop it.
        const std::string kName = UniqueScriptName("smatchet_ui_test_caught_work_limit");
        const ScopedApprovedScript script(
            *app, kName,
            "local _, err = pcall(string.find, ('a'):rep(100000), ('a*'):rep(20) .. 'b')\n"
            "log_info('work probe: ' .. tostring(err))\n"
            "log_info('work probe outlasted its limit')\n");
        IM_CHECK(script.Approved());
        app->RunFlatScriptAsync(kName);
        IM_CHECK(log.WaitFor(ctx, "Script execution timeout exceeded.", 60));
        // Reported by the host as the job's error, not by the script, which never gets to go on.
        IM_CHECK_EQ(log.Count("[LUA run]"), 1);
        IM_CHECK_EQ(log.Count("work probe"), 0);
        app->ConsumeScriptingWindowRequest();
    };
}

void RegisterTicketsAfterLimitCase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaRunLimits", "TicketsAfterTheJobLimit");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!SmatchetUiTestHasJiraFixture()) {
            ctx->LogInfo("SKIP: SMATCHET_TEST_JIRA_BACKEND_FIXTURE not set — no tickets to load");
            return;
        }
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        app->SyncWithBackend();
        for (int frame = 0; frame < 600 && app->IsSyncPendingOrActive(); ++frame) {
            ctx->Yield();
        }
        const int tickets = static_cast<int>(app->GetActiveTickets().size());
        IM_CHECK_GE(tickets, 2);

        AutomationLog& log = AutomationLog::Of(*app);
        log.Clear();
        const std::string kName = UniqueScriptName("smatchet_ui_test_ticket_limit");
        // The first ticket uses up the job's limit, the others cost next to nothing.
        const ScopedApprovedScript script(*app, kName,
                                          "local first = true\n"
                                          "function process_ticket(ticket)\n"
                                          "    if first then first = false; while true do end end\n"
                                          "    log_info('ticket probe ran')\n"
                                          "end\n");
        IM_CHECK(script.Approved());
        app->RunAutoScript(kName, {}, /*processAll=*/true);
        IM_CHECK(log.WaitFor(ctx, "instruction budget exceeded", 60));
        IM_CHECK(log.WaitFor(ctx, "tickets not processed: " + std::to_string(tickets - 1)));
        IM_CHECK_EQ(log.Count("ticket probe ran"), 0);
        app->ConsumeScriptingWindowRequest();
    };
}

void RegisterConsoleLimitCase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaRunLimits", "ConsoleSnippetCatchesItsLimit");
    t->TestFunc = [](ImGuiTestContext*) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        std::string err;
        std::string summary;
        IM_CHECK(
            !app->ExecuteLuaConsoleSnippet("pcall(function() while true do end end) return 'went on'", err, summary));
        IM_CHECK(err.find("timeout exceeded") != std::string::npos);
        AutomationLog& log = AutomationLog::Of(*app);
        log.Clear();
        // The handler ends by itself, well past the limit of one run. This is the app's own xpcall.
        IM_CHECK(!app->ExecuteLuaConsoleSnippet(
            "xpcall(function() while true do end end,\n"
            "       function() for i = 1, 1000000 do end log_info('handler went on') end)\n"
            "return 'went on'",
            err, summary));
        IM_CHECK(err.find("timeout exceeded") != std::string::npos);
        IM_CHECK_EQ(log.Count("handler went on"), 0);
        // The next run starts with a limit of its own.
        IM_CHECK(app->ExecuteLuaConsoleSnippet("return 'fresh'", err, summary));
        IM_CHECK_STR_EQ(summary.c_str(), "fresh");
        app->ConsumeScriptingWindowRequest();
    };
}

void RegisterSourceFileCase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaRunLimits", "ApprovedSourceFileRuns");
    t->TestFunc = [](ImGuiTestContext*) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const std::string kName = UniqueScriptName("smatchet_ui_test_source");
        // A BOM and a shebang line, as an editor or a Unix user may leave them.
        const ScopedApprovedScript script(*app, kName, "\xEF\xBB\xBF#!/usr/bin/lua\nreturn 'ran ' .. args.who\n");
        IM_CHECK(script.Approved());

        nlohmann::json args = nlohmann::json::object();
        args["who"] = "here";
        std::string err;
        const std::string ret = app->ExecuteLuaScriptForMcp(kName, args, err);
        IM_CHECK_STR_EQ(ret.c_str(), "ran here");
        IM_CHECK_STR_EQ(err.c_str(), "");
    };
}

void RegisterPrecompiledSetupCase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaRunLimits", "PrecompiledSetupScript");
    t->TestFunc = [](ImGuiTestContext*) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        AutomationLog& log = AutomationLog::Of(*app);
        log.Clear();

        const std::string kName = UniqueScriptName("smatchet_ui_test_precompiled_setup");
        const ScopedApprovedScript script(*app, kName, PrecompiledChunk("log_info('setup probe ran')"),
                                          ApprovedBy::EarlierVersion);
        IM_CHECK(script.Approved());
        app->RunLuaSetupScript(kName);
        IM_CHECK_EQ(log.Count(kBinaryRefused), 1);

        // Any registered tool replays the setup scripts on a fresh state.
        std::string err;
        std::string summary;
        IM_CHECK(app->ExecuteLuaConsoleSnippet(
            "mcp.register_tool({ name = '__setup_probe_tool', description = 'probe', parameters_json = '{}' },\n"
            "                  function() return '' end)\n",
            err, summary));
        app->ExecuteLuaMcpTool("__setup_probe_tool", "{}", err);
        app->ConsumeScriptingWindowRequest();
        IM_CHECK_EQ(log.Count(kBinaryRefused), 2);
        IM_CHECK_EQ(log.Count("setup probe ran"), 0);
    };
}

/// Runs to its end by itself, but not within the limit of one setup run.
const char* const kLongLoop = "for i = 1, 1000000 do end\n";

void RegisterHalfSetUpToolCase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaRunLimits", "ToolRefusedAfterStoppedSetup");
    t->TestFunc = [](ImGuiTestContext*) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        AutomationLog& log = AutomationLog::Of(*app);
        log.Clear();
        const std::string kName = UniqueScriptName("smatchet_ui_test_long_setup");
        const std::string kTool = "__long_setup_tool_" + UniqueStamp();
        const ScopedApprovedScript script(*app, kName,
                                          "mcp.register_tool({ name = '" + kTool +
                                              "', description = 'probe', parameters_json = '{}' },\n"
                                              "    function() log_info('half-set-up tool ran') return 'ran' end)\n" +
                                              kLongLoop);
        IM_CHECK(script.Approved());
        app->RunLuaSetupScript(kName); // stopped by the limit, after it registered the tool

        std::string err;
        const std::string ret = app->ExecuteLuaMcpTool(kTool, "{}", err);
        app->ConsumeScriptingWindowRequest();
        IM_CHECK_STR_EQ(ret.c_str(), "");
        IM_CHECK(err.find(kName) != std::string::npos);
        IM_CHECK(err.find("100000 instructions") != std::string::npos);
        IM_CHECK_EQ(log.Count("half-set-up tool ran"), 0);
    };
}

void RegisterHalfSetUpJobCase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaRunLimits", "JobsRefusedAfterStoppedSetup");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        AutomationLog& log = AutomationLog::Of(*app);
        log.Clear();
        const std::string kAction = "half_set_up_action_" + UniqueStamp();
        const std::string kFlat = UniqueScriptName("smatchet_ui_test_after_setup");
        const ScopedApprovedScript flat(*app, kFlat, "log_info('job probe ran')\n");
        IM_CHECK(flat.Approved());
        {
            const std::string kName = UniqueScriptName("smatchet_ui_test_long_setup");
            const ScopedApprovedScript setup(*app, kName,
                                             "function " + kAction + "() log_info('job probe ran') end\n" +
                                                 "ui.register_ticket_action('" + kAction + "', '" + kAction + "')\n" +
                                                 "ui.register_global_action('" + kAction + "', '" + kAction + "')\n" +
                                                 kLongLoop);
            IM_CHECK(setup.Approved());
            app->RunLuaSetupScript(kName);

            const std::string refused = "not started: the setup script " + kName + " ";
            app->ExecuteLuaTicketAction(kAction, "SMAT-1");
            app->ExecuteLuaGlobalAction(kAction);
            app->RunFlatScriptAsync(kFlat);
            IM_CHECK(log.WaitFor(ctx, refused, 10, 3));
            IM_CHECK_EQ(log.Count("job probe ran"), 0);
        }
        // Only a stopped setup script holds jobs back: one that fails in another way, like the file that is
        // gone now, does not.
        app->RunFlatScriptAsync(kFlat);
        IM_CHECK(log.WaitFor(ctx, "job probe ran"));
        app->ConsumeScriptingWindowRequest();
    };
}

/// The audit source a command saw when a script ran it from the given place.
std::map<std::string, std::string>& AuditSourcesSeen() {
    static std::map<std::string, std::string> seen;
    return seen;
}

/// What the callbacks of a script's window and a cell renderer do is the script's: the audit trail must not name the
/// user.
void RegisterDrawCodeAuditCase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaRunLimits", "DrawCodeIsAuditedAsLua");
    static bool s_drawCell = false;
    t->GuiFunc = [](ImGuiTestContext*) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (!s_drawCell || app == nullptr) {
            return;
        }
        s_drawCell = false;
        ImGui::Begin("##audit_probe_cell", nullptr, ImGuiWindowFlags_NoSavedSettings);
        CachedTicket ticket;
        ticket.id = "AUDITPROBE-1";
        app->TryRenderCachedLuaField("summary", ticket, "raw", 120.0f, nullptr, /*allowEdits=*/false);
        ImGui::End();
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        AuditSourcesSeen().clear();
        const std::string kProbe = "test.lua_draw_audit_probe";
        if (!app->Commands().HasExact(kProbe)) { // stays registered until the app exits
            smatchet::cmd::Command probe;
            probe.Name = kProbe;
            probe.Handler = [](const nlohmann::json& args, const smatchet::cmd::CommandContext&) {
                AuditSourcesSeen()[args.value("from", std::string())] = FieldEditAuditSource::Current();
                return smatchet::cmd::CommandResult::Success(nlohmann::json::object());
            };
            app->Commands().Register(std::move(probe));
        }
        std::string err;
        std::string summary;
        IM_CHECK(app->ExecuteLuaConsoleSnippet(
            "local function probe(from) commands.invoke('test.lua_draw_audit_probe', {from = from}) end\n"
            "ui.register_window('__audit_probe_window', function(draw)\n"
            "  draw:button('AuditProbe', function() probe('button') end)\n"
            "  draw:input_text('AuditInput', '', 32, function() probe('input') end)\n"
            "end)\n",
            err, summary));
        ctx->Yield(3); // the Lua plugin draws the window
        // The draw list numbers its widgets.
        ctx->ItemInputValue("//__audit_probe_window/AuditInput##it1", "typed");
        ctx->ItemClick("//__audit_probe_window/AuditProbe##b0");
        ctx->Yield(2);
        const std::string kCell = UniqueScriptName("smatchet_ui_test_audit_cell");
        const ScopedApprovedScript cell(*app, kCell,
                                        "function render_audit_probe()\n"
                                        "  commands.invoke('test.lua_draw_audit_probe', {from = 'cell'})\n"
                                        "  return true\n"
                                        "end\n");
        IM_CHECK(cell.Approved());
        const bool bound = app->ScenarioRegisterLuaCachedProvider("summary", "render_audit_probe",
                                                                  std::vector<std::string>{kCell}, err);
        s_drawCell = bound;
        ctx->Yield(2);
        app->ScenarioUnregisterLuaCachedProvider("summary");
        app->ExecuteLuaConsoleSnippet("ui.unregister_window('__audit_probe_window')\n", err, summary);
        IM_CHECK(bound);
        IM_CHECK_STR_EQ(AuditSourcesSeen()["button"].c_str(), "lua");
        IM_CHECK_STR_EQ(AuditSourcesSeen()["input"].c_str(), "lua");
        IM_CHECK_STR_EQ(AuditSourcesSeen()["cell"].c_str(), "lua");
    };
}

} // namespace

extern "C" void SmatchetRegisterLuaScriptRunLimitsTests(ImGuiTestEngine* engine) {
    RegisterDrawCodeAuditCase(engine);
    RegisterPrecompiledTextCase(engine);
    RegisterPrecompiledFileCase(engine);
    RegisterPrecompiledJobCase(engine);
    RegisterCaughtJobLimitCase(engine);
    RegisterCaughtJobWorkLimitCase(engine);
    RegisterTicketsAfterLimitCase(engine);
    RegisterConsoleLimitCase(engine);
    RegisterSourceFileCase(engine);
    RegisterPrecompiledSetupCase(engine);
    RegisterHalfSetUpToolCase(engine);
    RegisterHalfSetUpJobCase(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS && SMATCHET_WITH_LUA_AUTOMATION
