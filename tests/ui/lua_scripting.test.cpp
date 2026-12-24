// lua_scripting.test.cpp — bucket-E tests for Lua entry points that need a live AppController and an ImGui frame: cell
// provider callbacks, tool registration from another Lua state, and the Scripting window's work with script files.

#if defined(SMATCHET_BUILD_UI_TESTS) && defined(SMATCHET_WITH_LUA_AUTOMATION)

#include "AppController.h"
#include "ILuaBindingHost.h"
#include "Logger.h"
#include "Ui/SmatchetToast.h"
#include "SmatchetUiSession.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

// Defined in Source/Core/src/Commands/Scenarios/UiTestScenario.cpp; the live AppController.
AppController* SmatchetActiveUiTestAppController();

namespace {

template <typename Predicate> bool YieldUntil(ImGuiTestContext* ctx, Predicate done, int maxFrames = 600) {
    for (int i = 0; i < maxFrames; ++i) {
        if (done()) {
            return true;
        }
        ctx->Yield();
    }
    return done();
}

bool RunLua(AppController& app, const std::string& code) {
    std::string err;
    std::string summary;
    const bool ran = app.ExecuteLuaConsoleSnippet(code, err, summary);
    if (!ran) {
        LOG_WARN("ui_test Lua snippet failed: %s", err.c_str());
    }
    return ran;
}

/// A script file in the app's Scripts folder. What was there before comes back on destruction.
class ScopedScriptFile {
  public:
    ScopedScriptFile(const AppController& app, const std::string& name)
        : path_(ghc::filesystem::u8path(app.ResolveLuaScriptPath(name))) {
        std::error_code ec;
        createdDir_ = ghc::filesystem::create_directories(path_.parent_path(), ec);
        existed_ = ghc::filesystem::exists(path_, ec);
        if (existed_) {
            before_ = Read();
        }
    }
    ~ScopedScriptFile() {
        std::error_code ec;
        if (existed_) {
            Write(before_);
        } else {
            ghc::filesystem::remove(path_, ec);
        }
        if (createdDir_) {
            ghc::filesystem::remove(path_.parent_path(), ec); // only when empty
        }
    }
    ScopedScriptFile(const ScopedScriptFile&) = delete;
    ScopedScriptFile& operator=(const ScopedScriptFile&) = delete;

    void Write(const std::string& text) const {
        std::ofstream out(path_.string(), std::ios::binary | std::ios::trunc);
        out << text;
    }
    void Remove() const {
        std::error_code ec;
        ghc::filesystem::remove(path_, ec);
    }
    bool Exists() const {
        std::error_code ec;
        return ghc::filesystem::exists(path_, ec);
    }
    std::string Read() const {
        /* PILLAR2_WORKER_ONLY */ // est-latency: 1ms - test harness (TestFunc coroutine), not the product UI thread
        std::ifstream in(path_.string(), std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }

  private:
    ghc::filesystem::path path_;
    std::string before_;
    bool existed_ = false;
    bool createdDir_ = false;
};

ImGuiWindow* ActiveWindowNamed(const char* part) {
    for (ImGuiWindow* w : GImGui->Windows) {
        if (w->Active && std::strstr(w->Name, part) != nullptr) {
            return w;
        }
    }
    return nullptr;
}

/// The Scripting window, driven the way a user drives it.
class ScriptingWindow {
  public:
    explicit ScriptingWindow(ImGuiTestContext* ctx) : ctx_(ctx), wasOpen_(g_ui.showLuaAutomationWindow) {
        const char* clip = ImGui::GetClipboardText();
        clipboard_ = clip != nullptr ? clip : "";
        SmatchetToastManager::Instance().DismissAllLive(); // one of an earlier test can cover a button
        g_ui.showLuaAutomationWindow = true;
        g_ui.requestScriptingEditorTabFocus = true;
        live_ = YieldUntil(ctx_, [] {
            g_ui.requestLuaAutomationFocus = true;
            return ActiveWindowNamed("##lua_text_editor") != nullptr;
        });
        ctx_->Yield(5); // the focus request above is spent before the first click
    }
    ~ScriptingWindow() {
        ImGui::SetClipboardText(clipboard_.c_str());
        g_ui.showLuaAutomationWindow = wasOpen_;
    }
    ScriptingWindow(const ScriptingWindow&) = delete;
    ScriptingWindow& operator=(const ScriptingWindow&) = delete;

    bool Live() const { return live_; }

    /// Picks `name` in the File list and waits for its text. Discards what the editor held.
    void Open(const char* name) {
        const ImGuiWindow* const pane = ActiveWindowNamed("##lua_script_pane");
        IM_CHECK(pane != nullptr);
        ctx_->ItemClick(
            ctx_->GetID("##lua_main_tabs/Scripts/##script_pick", pane->ID)); // a combo has no wildcard label
        ctx_->Yield(2);
        ctx_->ItemClick((std::string("//$FOCUSED/") + name).c_str());
        ctx_->Yield(2);
        if (ActiveWindowNamed("##lua_unsaved_switch") != nullptr) {
            ctx_->ItemClick("//$FOCUSED/Discard");
        }
        ctx_->Yield(2);
        Click("Reload from disk"); // the script may have been open already, with older text
    }
    void Click(const char* button) {
        ctx_->SetRef("Scripting");
        g_ui.gridEditError.clear();
        g_ui.gridEditSuccess.clear();
        SmatchetToastManager::Instance().DismissAllLive();
        ctx_->Yield();
        ctx_->ItemClick((std::string("**/") + button).c_str());
        const bool answered = YieldUntil(ctx_, [] {
            return !g_ui.gridEditError.empty() || !g_ui.gridEditSuccess.empty() ||
                   ActiveWindowNamed("##lua_overwrite_disk") != nullptr;
        });
        IM_CHECK_NO_RET(answered);
    }
    void AnswerOverwrite(const char* button) {
        g_ui.gridEditError.clear();
        g_ui.gridEditSuccess.clear();
        ctx_->Yield(2);
        ctx_->ItemClick((std::string("//$FOCUSED/") + button).c_str());
        ctx_->Yield(2);
    }
    bool WaitForMessage() {
        return YieldUntil(ctx_, [] { return !g_ui.gridEditError.empty() || !g_ui.gridEditSuccess.empty(); });
    }
    void TypeAll(const char* text) {
        FocusEditor();
        ctx_->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx_->KeyPress(ImGuiKey_Delete);
        ctx_->KeyChars(text);
        ctx_->Yield(2);
    }
    std::string Text() {
        FocusEditor();
        ImGui::SetClipboardText("");
        ctx_->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx_->KeyPress(ImGuiMod_Ctrl | ImGuiKey_C);
        ctx_->KeyPress(ImGuiMod_Ctrl | ImGuiKey_End);
        const char* text = ImGui::GetClipboardText();
        return text != nullptr ? text : "";
    }

  private:
    void FocusEditor() {
        const ImGuiWindow* editor = ActiveWindowNamed("##lua_text_editor");
        if (editor == nullptr) {
            return;
        }
        const ImRect box = editor->InnerRect;
        ctx_->MouseMoveToPos(ImVec2(box.GetCenter().x, box.Max.y - 10.0f));
        ctx_->MouseClick();
        ctx_->Yield(2);
    }

    ImGuiTestContext* ctx_;
    bool wasOpen_;
    bool live_ = false;
    std::string clipboard_;
};

const char* const kScript = "RunLua.lua";

void RegisterRunKeepsNewerFile(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "RunNeverOverwritesANewerFile");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const ScopedScriptFile file(*app, kScript);
        file.Write("return 'first'");
        ScriptingWindow window(ctx);
        IM_CHECK(window.Live());
        window.Open(kScript);

        // Another program saves a newer version. The editor has no edits, so the run shows that version and stops.
        file.Write("return 'newer'");
        window.Click("Run");
        IM_CHECK_STR_EQ_NO_RET(file.Read().c_str(), "return 'newer'");
        IM_CHECK_STR_EQ_NO_RET(window.Text().c_str(), "return 'newer'");
        IM_CHECK_NO_RET(g_ui.gridEditError.find("changed on disk") != std::string::npos);

        window.Click("Run"); // the user has seen it now
        IM_CHECK_STR_EQ_NO_RET(g_ui.gridEditSuccess.c_str(), "RunLua.lua run finished");
        IM_CHECK_STR_EQ_NO_RET(file.Read().c_str(), "return 'newer'");
    };
}

void RegisterConflictAsks(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "SaveAsksWhenBothSidesChanged");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const ScopedScriptFile file(*app, kScript);
        file.Write("return 'first'");
        ScriptingWindow window(ctx);
        IM_CHECK(window.Live());
        window.Open(kScript);

        window.TypeAll("return 1 ");
        file.Write("return 'newer'");
        window.Click("Save");
        IM_CHECK(ActiveWindowNamed("##lua_overwrite_disk") != nullptr);
        window.AnswerOverwrite("Cancel");
        IM_CHECK_STR_EQ_NO_RET(file.Read().c_str(), "return 'newer'");
        IM_CHECK_STR_EQ_NO_RET(window.Text().c_str(), "return 1 ");

        window.Click("Save");
        IM_CHECK(ActiveWindowNamed("##lua_overwrite_disk") != nullptr);
        window.AnswerOverwrite("Reload");
        IM_CHECK_STR_EQ_NO_RET(window.Text().c_str(), "return 'newer'");
        IM_CHECK_STR_EQ_NO_RET(file.Read().c_str(), "return 'newer'");

        window.TypeAll("return 1 ");
        file.Write("return 'newest'");
        window.Click("Save");
        IM_CHECK(ActiveWindowNamed("##lua_overwrite_disk") != nullptr);
        window.AnswerOverwrite("Overwrite");
        IM_CHECK_NO_RET(window.WaitForMessage());
        IM_CHECK_STR_EQ_NO_RET(g_ui.gridEditSuccess.c_str(), "Saved RunLua.lua");
        IM_CHECK_STR_EQ_NO_RET(file.Read().c_str(), "return 1 "); // and no line break of the editor's own
    };
}

void RegisterCleanRunLeavesBytes(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "CleanRunLeavesTheFileAsItIs");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const ScopedScriptFile file(*app, kScript);
        const std::string windowsText = "local x = 1\r\nreturn x\r\n";
        file.Write(windowsText);
        ScriptingWindow window(ctx);
        IM_CHECK(window.Live());
        window.Open(kScript);
        window.Click("Run");
        IM_CHECK_STR_EQ_NO_RET(g_ui.gridEditSuccess.c_str(), "RunLua.lua run finished");
        IM_CHECK_NO_RET(file.Read() == windowsText);
    };
}

void RegisterMissingFileCanBeSaved(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "MissingScriptCanBeCreatedAndKeepsItsEdits");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const ScopedScriptFile file(*app, kScript);
        file.Remove();
        ScriptingWindow window(ctx);
        IM_CHECK(window.Live());
        window.Open(kScript);
        window.TypeAll("return 2 ");
        window.Click("Save");
        IM_CHECK_STR_EQ_NO_RET(g_ui.gridEditSuccess.c_str(), "Saved RunLua.lua");
        IM_CHECK_STR_EQ_NO_RET(file.Read().c_str(), "return 2 ");
    };
}

void RegisterVanishedFileKeepsEdits(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "EditsSurviveAScanThatMissesTheFile");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const char* const name = "UiTestVanishing.lua";
        const ScopedScriptFile file(*app, name);
        file.Write("return 'first'");
        ScriptingWindow window(ctx);
        IM_CHECK(window.Live());
        ctx->SleepNoSkip(0.5f, 0.02f); // a folder scan (every 0.35 s) has to list it
        window.Open(name);
        window.TypeAll("return 3 ");
        file.Remove();
        ctx->SleepNoSkip(1.0f, 0.02f); // two scans without it
        window.Click("Save");
        IM_CHECK_STR_EQ_NO_RET(g_ui.gridEditSuccess.c_str(), "Saved UiTestVanishing.lua");
        IM_CHECK_STR_EQ_NO_RET(file.Read().c_str(), "return 3 ");
        window.Open(kScript); // so the next test does not start on a deleted script
    };
}

struct CellVars {
    bool Rendered = false;
};

/// Counts the automation log lines that hold a text. A sink cannot be taken out again, so the count is shared.
std::shared_ptr<std::atomic<int>> CountLogLines(AppController& app, const std::string& text) {
    const std::shared_ptr<std::atomic<int>> count = std::make_shared<std::atomic<int>>(0);
    app.AddAutomationLogSink([count, text](const std::string& line) {
        if (line.find(text) != std::string::npos) {
            count->fetch_add(1);
        }
    });
    return count;
}

void RegisterCellCallbackInvalidatesCache(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "CellButtonMayInvalidateItsOwnCell");
    t->SetVarsDataType<CellVars>();
    t->GuiFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            return;
        }
        ImGui::Begin("LuaCellHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
        CachedTicket ticket;
        ticket.id = "UI-1";
        const bool drawn = app->TryRenderCachedLuaField("ui_test_cell", ticket, "raw", 200.0f, nullptr, true);
        ctx->GetVars<CellVars>().Rendered = drawn;
        ImGui::End();
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const std::shared_ptr<std::atomic<int>> recorded = CountLogLines(*app, "ui_test cell recorded");
        const std::shared_ptr<std::atomic<int>> clicked = CountLogLines(*app, "ui_test cell clicked UI-1/ui_test_cell");
        // The callback drops every cached cell, its own included, while that cell is being replayed; the commands
        // after the button then come from the list that was dropped.
        IM_CHECK(RunLua(*app, R"lua(
            register_field_display_cached('ui_test_cell', function(id, field, raw, width, ro, name, draw)
                assert(draw.active and draw.__gc == nil and draw.__index == nil and draw.new == nil)
                -- A C++ object is not a table of icons; reading one as a table writes over memory.
                register_field_icon_map('ui_test_icons', draw)
                log_info('ui_test cell recorded')
                draw:button('Again', function(ticket_id, field_id)
                    log_info('ui_test cell clicked ' .. ticket_id .. '/' .. field_id)
                    ui.invalidate_field_cache()
                end)
                for i = 1, 40 do
                    draw:text('a line long enough to live on the heap, number ' .. i)
                end
                return true
            end)
        )lua"));
        ctx->Yield(2);
        IM_CHECK_NO_RET(ctx->GetVars<CellVars>().Rendered);
        ctx->SetRef("LuaCellHost");
        ctx->ItemClick("**/Again##b0");
        ctx->Yield(2);
        ctx->ItemClick("**/Again##b0");
        ctx->Yield(2);
        IM_CHECK_NO_RET(ctx->GetVars<CellVars>().Rendered);
        IM_CHECK_EQ_NO_RET(clicked->load(), 2);
        IM_CHECK_EQ_NO_RET(recorded->load(), 3); // once at first, and again after each click
        IM_CHECK_NO_RET(RunLua(*app, "unregister_field_display_cached('ui_test_cell')"));
    };
}

void RegisterSnippetToolsStayOut(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "SnippetCannotAddToTheToolList");
    t->TestFunc = [](ImGuiTestContext*) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        IM_CHECK(app->GetLuaBindingHost() != nullptr);
        std::string err;
        // A snippet sent over MCP runs on a Lua state that is gone when the call ends; the list used to keep the
        // callback of a tool it registered, and dropping that later touched the freed state.
        const std::string ret = app->ExecuteLuaSnippetForMcp(
            "mcp.register_tool({name = 'ui_test_ghost', description = 'x'}, function() return 1 end) return 'ran'",
            nlohmann::json::object(), err);
        IM_CHECK_STR_EQ_NO_RET(err.c_str(), "");
        IM_CHECK_STR_EQ_NO_RET(ret.c_str(), "ran");
        const std::vector<smatchet::lua::McpToolDefinition> tools = app->GetLuaBindingHost()->GetLuaMcpTools();
        IM_CHECK_NO_RET(std::none_of(tools.begin(), tools.end(), [](const smatchet::lua::McpToolDefinition& d) {
            return d.name == "ui_test_ghost";
        }));
    };
}

void RegisterReplayedToolsStayOut(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "ReplayedSetupScriptKeepsOneToolThatWorks");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        IM_CHECK(app->GetLuaBindingHost() != nullptr);
        const char* const kSetup = "smatchet_ui_test_tool_setup.lua";
        const char* const kJob = "smatchet_ui_test_tool_job.lua";
        const ScopedScriptFile setup(*app, kSetup);
        setup.Write("mcp.register_tool({name = 'ui_test_replayed', description = 'x'}, function() return 'ok' end)");
        const ScopedScriptFile job(*app, kJob);
        job.Write("log_info('ui_test tool job done')");
        IM_CHECK(app->ApproveLuaScript(kSetup).has_value());
        IM_CHECK(app->ApproveLuaScript(kJob).has_value());
        app->RunLuaSetupScript(kSetup);

        // The job runs the setup script again on its own Lua state, which is gone when the job ends.
        const std::shared_ptr<std::atomic<int>> done = CountLogLines(*app, "ui_test tool job done");
        app->RunFlatScriptAsync(kJob);
        IM_CHECK(YieldUntil(ctx, [&done] { return done->load() > 0; }));
        app->RunFlatScriptAsync(kJob); // finishes only after the first job's state was closed
        IM_CHECK(YieldUntil(ctx, [&done] { return done->load() > 1; }));

        const std::vector<smatchet::lua::McpToolDefinition> tools = app->GetLuaBindingHost()->GetLuaMcpTools();
        IM_CHECK_EQ_NO_RET(
            std::count_if(tools.begin(), tools.end(),
                          [](const smatchet::lua::McpToolDefinition& d) { return d.name == "ui_test_replayed"; }),
            1);
        std::string err;
        IM_CHECK_STR_EQ_NO_RET(app->ExecuteLuaMcpTool("ui_test_replayed", "{}", err).c_str(), "ok");
        IM_CHECK_STR_EQ_NO_RET(err.c_str(), "");
        (void)app->RevokeLuaScript(kSetup);
        (void)app->RevokeLuaScript(kJob);
    };
}

void RegisterGlobalActionCommand(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "GlobalActionRunsByItsCommandName");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const std::shared_ptr<std::atomic<bool>> reached = std::make_shared<std::atomic<bool>>(false);
        app->AddAutomationErrorSink([reached](const std::string& line) {
            if (line.find("Function not found: ui_test_callback") != std::string::npos) {
                reached->store(true);
            }
        });
        // The action name differs from the callback name. The callback exists only here, not on the worker's state, so
        // the worker saying that it looked for it proves that the command started the action.
        IM_CHECK(RunLua(*app, "ui.register_global_action('UI test action', 'ui_test_callback')"));
        IM_CHECK(RunLua(*app, "local r = commands.invoke('lua.UI test action'); assert(r.ok, 'not started')"));
        IM_CHECK_NO_RET(YieldUntil(ctx, [&reached] { return reached->load(); }));

        IM_CHECK(RunLua(*app, "ui.register_global_action('UI test action', '')")); // an empty callback removes it
        IM_CHECK_NO_RET(RunLua(*app, "local r = commands.invoke('lua.UI test action'); assert(not r.ok)"));
    };
}

struct CreateVars {
    bool Ran = false;
    bool Refused = false;
};

void RegisterCreateRefusedHere(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "LiveCreateIsRefusedOnTheUiThread");
    t->SetVarsDataType<CreateVars>();
    // From the GuiFunc, because the test engine runs a TestFunc on a thread of its own.
    t->GuiFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        CreateVars& vars = ctx->GetVars<CreateVars>();
        if (app == nullptr || vars.Ran) {
            return;
        }
        vars.Ran = true;
        vars.Refused = RunLua(*app, "local r, err = smatchet.create_issue({summary = 'x'})\n"
                                    "assert(r == nil and err:find('window would freeze', 1, true), err)");
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK(YieldUntil(ctx, [ctx] { return ctx->GetVars<CreateVars>().Ran; }));
        IM_CHECK_NO_RET(ctx->GetVars<CreateVars>().Refused);
    };
}

void RegisterSandboxHasItsOwnGlobals(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "ScriptCannotReplaceTheRealGlobals");
    t->TestFunc = [](ImGuiTestContext*) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        IM_CHECK_NO_RET(RunLua(*app, "assert(_G.log_info == log_info and not _G.dofile and not _G.setmetatable)\n"
                                     "_G.ui_test_leak = true; assert(ui_test_leak)"));
        IM_CHECK_NO_RET(RunLua(*app, "assert(ui_test_leak == nil)")); // the next snippet has a sandbox of its own
        IM_CHECK_NO_RET(RunLua(*app, "assert(Ticket == nil and SmatchetDrawList == nil)")); // they hold the destructor
    };
}

/// The driver adds an action to the setup script before the app starts (UI_TEST_STARTUP_ACTION names it).
void RegisterStartupActionIsACommand(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "StartupActionIsACommand");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const char* const name = std::getenv("UI_TEST_STARTUP_ACTION");
        if (name == nullptr) {
            ctx->LogInfo("SKIP: UI_TEST_STARTUP_ACTION is not set; run the test-ui-lua-run-limits driver");
            return;
        }
        const std::vector<std::string> actions = app->GetLuaGlobalActionNames();
        IM_CHECK(std::find(actions.begin(), actions.end(), name) != actions.end());
        IM_CHECK_NO_RET(app->Commands().HasExact(std::string("lua.") + name));

        // From outside the app nobody clicked it, so it needs a confirmation.
        smatchet::cmd::CommandContext mcp;
        mcp.Source = smatchet::cmd::CommandSource::Mcp;
        const smatchet::cmd::CommandResult refused =
            app->Commands().Dispatch(std::string("lua.") + name, nlohmann::json::object(), mcp);
        IM_CHECK_NO_RET(refused.Error.Code == smatchet::cmd::ErrorCode::ConfirmRequired);
        smatchet::cmd::CommandContext console;
        console.Source = smatchet::cmd::CommandSource::Unreal;
        IM_CHECK_NO_RET(
            app->Commands().Dispatch(std::string("lua.") + name, nlohmann::json::object(), console).Error.Code ==
            smatchet::cmd::ErrorCode::ConfirmRequired);
        mcp.ConfirmedDestructive = true;
        IM_CHECK_NO_RET(app->Commands().Dispatch(std::string("lua.") + name, nlohmann::json::object(), mcp).Ok);
    };
}

} // namespace

extern "C" void SmatchetRegisterLuaScriptingTests(ImGuiTestEngine* engine) {
    RegisterRunKeepsNewerFile(engine);
    RegisterConflictAsks(engine);
    RegisterCleanRunLeavesBytes(engine);
    RegisterMissingFileCanBeSaved(engine);
    RegisterVanishedFileKeepsEdits(engine);
    RegisterCellCallbackInvalidatesCache(engine);
    RegisterSnippetToolsStayOut(engine);
    RegisterReplayedToolsStayOut(engine);
    RegisterGlobalActionCommand(engine);
    RegisterCreateRefusedHere(engine);
    RegisterSandboxHasItsOwnGlobals(engine);
    RegisterStartupActionIsACommand(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS && SMATCHET_WITH_LUA_AUTOMATION
