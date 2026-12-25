// lua_scripting.test.cpp — bucket-E tests for Lua entry points that need a live AppController and an ImGui frame: cell
// provider callbacks, tool registration from another Lua state, and the Scripting window's work with script files.

#if defined(SMATCHET_BUILD_UI_TESTS) && defined(SMATCHET_WITH_LUA_AUTOMATION)

#include "AppController.h"
#include "ILuaBindingHost.h"
#include "Lua/LuaRunTarget.h"
#include "LuaConsole.h"
#include "LuaConsolePlugin.h"
#include "Logger.h"
#include "SmatchetFieldIconRender.h"
#include "TrackerFieldSchema.h"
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
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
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

struct ConsoleVars {
    LuaConsole Console;
    int DrawnFrames = 0;
};

/// A script on a worker reports while the panel is drawn. A missing lock shows up in an ASan build, though not in every
/// run, and no CI lane runs the UI tests in one: run it there by hand after a change to LuaConsole (#2902).
void RegisterConsoleTakesWorkerLines(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "WorkerLinesArriveWhileThePanelIsDrawn");
    t->SetVarsDataType<ConsoleVars>();
    t->GuiFunc = [](ImGuiTestContext* ctx) {
        ConsoleVars& vars = ctx->GetVars<ConsoleVars>();
        ImGui::SetNextWindowSize(ImVec2(500.0f, 400.0f));
        if (ImGui::Begin("Lua console test", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
            vars.Console.DrawPanelContents();
            ++vars.DrawnFrames;
        }
        ImGui::End();
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ConsoleVars& vars = ctx->GetVars<ConsoleVars>();
        LuaConsole& console = vars.Console;
        const int drawnBefore = vars.DrawnFrames;
        std::atomic<bool> stop{false};
        std::future<void> worker = std::async(std::launch::async, [&console, &stop] {
            for (int i = 0; !stop.load(); ++i) {
                console.AddError("error " + std::to_string(i)); // over the cap, so old lines are dropped as well
                console.AddLog("line " + std::to_string(i));
                std::this_thread::sleep_for(std::chrono::microseconds(50)); // let the panel have the lock
            }
            console.AddError("last error");
        });
        ctx->Yield(60);
        stop.store(true);
        worker.get();
        IM_CHECK_GT(vars.DrawnFrames, drawnBefore + 30);
        IM_CHECK_NO_RET(console.AllText().find("last error") != std::string::npos);
    };
}

void RegisterConsoleOutlivesItsWindow(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "ScriptLinesAfterTheWindowIsGone");
    t->TestFunc = [](ImGuiTestContext*) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        {
            LuaConsolePlugin plugin;
            plugin.OnEarlyInit(*app); // adds its sinks, which nothing takes out again
        }
        IM_CHECK(RunLua(*app, "log_info('ui_test line after the window is gone')"));
    };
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
                draw:progress_bar(0.5) -- sizes and alpha may be left out
                draw:image('no_such_icon.png')
                draw:dummy(10)
                draw:push_color(0, 1, 0, 0)
                draw:pop_color()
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
        IM_CHECK(app->RunLuaSetupScript(kSetup).has_value());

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

void RegisterDrawOnlyInAFrame(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "ImGuiCallsOffTheUiThreadAreRefused");
    t->TestFunc = [](ImGuiTestContext*) { // runs on the test engine's own thread, as an action runs on a worker
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        for (const char* call : {"text, 'x'", "text_unformatted, 'x'", "image, 'x.png', 1, 1", "same_line", "separator",
                                 "progress_bar, 0.5, 10, 10", "get_content_region_avail", "button, 'x'"}) {
            IM_CHECK_NO_RET(
                RunLua(*app, std::string("local ok, err = pcall(imgui.") + call +
                                 ") assert(not ok and tostring(err):find('while the window', 1, true), err)"));
        }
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

void RegisterCutOffLetterIsDrawn(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "ACutOffLetterDoesNotReadPastItsLine");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const ScopedScriptFile file(*app, kScript);
        file.Write("return 1 --\xFC"); // announces six bytes and has one; the memory check is the sanitizer build's
        ScriptingWindow window(ctx);
        IM_CHECK(window.Live());
        window.Open(kScript);
        ctx->Yield(3);
        IM_CHECK_NO_RET(window.Text() == "return 1 --\xFC");
        ctx->KeyPress(ImGuiKey_End); // the text position after that letter is the end of the line
        ctx->KeyChars("ab");
        ctx->KeyPress(ImGuiKey_Backspace);
        ctx->Yield(2);
        IM_CHECK_NO_RET(window.Text() == "return 1 --\xFC"
                                         "a");
    };
}

int g_iconLoads = 0;

void CountIconLoad(std::function<void()> /*task*/) { ++g_iconLoads; }

void RegisterIconMapStaysLocal(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "IconMapNeverOpensANetworkPath");
    t->TestFunc = [](ImGuiTestContext*) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        IM_CHECK(RunLua(*app, "register_field_icon_map('ui_test_icon', {high = '//ui-test.invalid/share/x.png', "
                              "low = '\\\\\\\\ui-test.invalid\\\\share\\\\x.png', out = '/ui_test_outside/x.png'})"));
        TrackerField field;
        field.Id = "ui_test_icon";
        g_iconLoads = 0;
        SmatchetFieldIconRender::SetIconTaskLauncherForTest(&CountIconLoad);
        for (const char* value : {"high", "low", "out"}) {
            SmatchetLoadedIconTexture icon;
            std::string error;
            IM_CHECK_NO_RET(!SmatchetFieldIconRender::TryGetInlineFieldIconTexture(*app, field, value, icon, error));
        }
        SmatchetFieldIconRender::SetIconTaskLauncherForTest(nullptr);
        IM_CHECK_EQ_NO_RET(g_iconLoads, 0); // refused before anything would open the file
        IM_CHECK_NO_RET(RunLua(*app, "unregister_field_icon_map('ui_test_icon')"));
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

/// Approves a script at its present content and runs it as a setup script.
VoidResult ApproveAndSetUp(AppController& app, const char* name) {
    const VoidResult approved = app.ApproveLuaScript(name);
    return approved.has_value() ? app.RunLuaSetupScript(name) : approved;
}

bool HasAction(const AppController& app, const char* name) {
    const std::vector<std::string> actions = app.GetLuaGlobalActionNames();
    return std::find(actions.begin(), actions.end(), name) != actions.end();
}

bool HasTool(AppController& app, const char* name) {
    const std::vector<smatchet::lua::McpToolDefinition> tools = app.GetLuaBindingHost()->GetLuaMcpTools();
    return std::any_of(tools.begin(), tools.end(),
                       [name](const smatchet::lua::McpToolDefinition& d) { return d.name == name; });
}

void RegisterReloadDropsRemoved(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "ReloadDropsWhatTheScriptNoLongerRegisters");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        IM_CHECK(app->GetLuaBindingHost() != nullptr);
        const char* const kSetup = "smatchet_ui_test_reload_setup.lua";
        const ScopedScriptFile setup(*app, kSetup);
        setup.Write("ui.register_global_action('ui_test keep', 'a')\n"
                    "ui.register_global_action('ui_test gone', 'b')\n"
                    "ui.register_window('ui_test gone window', function(draw) draw:text('x') end)\n"
                    "mcp.register_tool({name = 'ui_test_gone', description = 'x'}, function() return 'ok' end)");
        IM_CHECK(ApproveAndSetUp(*app, kSetup).has_value());
        IM_CHECK(HasAction(*app, "ui_test gone") && HasTool(*app, "ui_test_gone"));
        IM_CHECK(YieldUntil(ctx, [] { return ActiveWindowNamed("ui_test gone window") != nullptr; }));

        // Fails after its first line: what the last good run set up stays.
        setup.Write("ui.register_global_action('ui_test keep', 'a')\nerror('ui_test boom')");
        const VoidResult failed = ApproveAndSetUp(*app, kSetup);
        IM_CHECK(!failed.has_value());
        IM_CHECK_NO_RET(failed.error().find("ui_test boom") != std::string::npos);
        IM_CHECK_NO_RET(HasAction(*app, "ui_test gone") && HasTool(*app, "ui_test_gone"));

        setup.Write("ui.register_global_action('ui_test keep', 'a')");
        IM_CHECK(ApproveAndSetUp(*app, kSetup).has_value());
        IM_CHECK_NO_RET(HasAction(*app, "ui_test keep"));
        IM_CHECK_NO_RET(!HasAction(*app, "ui_test gone") && !HasTool(*app, "ui_test_gone"));
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return ActiveWindowNamed("ui_test gone window") == nullptr; }));

        // A scenario that looks for a cell provider runs the script again. Its registrations stay the script's.
        std::string err;
        IM_CHECK_NO_RET(!app->ScenarioRegisterLuaCachedProvider("summary", "render_ui_test_missing", {kSetup}, err));
        IM_CHECK_NO_RET(err.find("does not define a global function") != std::string::npos); // so it did run
        IM_CHECK_NO_RET(HasAction(*app, "ui_test keep"));

        setup.Write("return 1");
        IM_CHECK(ApproveAndSetUp(*app, kSetup).has_value());
        IM_CHECK_NO_RET(!HasAction(*app, "ui_test keep"));
        (void)app->RevokeLuaScript(kSetup);
        app->ConsumeScriptingWindowRequest();
    };
}

/// Puts the setup script of the app back in force. Declare it before the ScopedScriptFile that restores the file.
class HooksRunAgain {
  public:
    explicit HooksRunAgain(AppController& app) : app_(app) {}
    ~HooksRunAgain() {
        (void)ApproveAndSetUp(app_, "SmatchetHooks.lua");
        app_.ConsumeScriptingWindowRequest();
    }
    HooksRunAgain(const HooksRunAgain&) = delete;
    HooksRunAgain& operator=(const HooksRunAgain&) = delete;

  private:
    AppController& app_;
};

/// A command that goes to the UI thread, which waits for this one: frames must run meanwhile.
smatchet::cmd::CommandResult DispatchWhileFramesRun(ImGuiTestContext* ctx, AppController& app, const char* name,
                                                    const nlohmann::json& args) {
    std::future<smatchet::cmd::CommandResult> answer = std::async(std::launch::async, [&app, name, &args] {
        smatchet::cmd::CommandContext palette;
        palette.Source = smatchet::cmd::CommandSource::Palette;
        return app.Commands().Dispatch(name, args, palette);
    });
    while (answer.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        ctx->Yield();
    }
    return answer.get();
}

void RegisterHooksErrorShown(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "HooksRunSaysWhenTheScriptFailed");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const HooksRunAgain restore(*app);
        const ScopedScriptFile hooks(*app, "SmatchetHooks.lua");
        hooks.Write("error('ui_test hooks boom')");
        IM_CHECK(app->ApproveLuaScript("SmatchetHooks.lua").has_value());
        ScriptingWindow window(ctx);
        IM_CHECK(window.Live());
        window.Open("SmatchetHooks.lua");
        window.Click("Run");
        IM_CHECK_NO_RET(g_ui.gridEditError.find("ui_test hooks boom") != std::string::npos);
        IM_CHECK_STR_EQ_NO_RET(g_ui.gridEditSuccess.c_str(), "");

        const smatchet::cmd::CommandResult reload =
            DispatchWhileFramesRun(ctx, *app, "automation.reload-hooks", nlohmann::json::object());
        IM_CHECK_NO_RET(!reload.Ok && reload.Error.Message.find("ui_test hooks boom") != std::string::npos);
        window.Open(kScript);
    };
}

// Deletes the queued creates whose draft contains `marker`; returns the tracker site each one was queued for.
std::vector<std::string> TakeQueuedCreates(AppController& app, const std::string& marker) {
    std::vector<std::int64_t> ids;
    std::vector<std::string> sites;
    for (const PendingCreate& row : app.GetPendingCreates()) {
        if (row.Payload.find(marker) != std::string::npos) {
            ids.push_back(row.Id);
            sites.push_back(row.BackendKey);
        }
    }
    app.DeletePendingCreates(ids);
    return sites;
}

void RegisterRunKeepsItsPane(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaScripting", "ARunStaysWithThePaneItStartedFrom");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const PendingActionTarget start = app->LatchPendingActionTarget();
        if (start.Backend == nullptr || app->GetActiveTicketsSnapshot()->empty()) {
            ctx->LogInfo("SKIP: needs the fixture's loaded tickets");
            return;
        }
        {
            // With its own pane focused, a create from a worker goes through the UI thread and gets an answer.
            const ScopedScriptFile job(*app, kScript);
            job.Write("local r = smatchet.create_issue({summary = 'ui_test create from a job', offline = true})\n"
                      "log_info('ui_test create answered ' .. tostring(r ~= nil and (r.ok or #r.error > 0)))");
            IM_CHECK(app->ApproveLuaScript(kScript).has_value());
            const std::shared_ptr<std::atomic<int>> answered = CountLogLines(*app, "ui_test create answered true");
            app->RunFlatScriptAsync(kScript);
            IM_CHECK_NO_RET(YieldUntil(ctx, [&answered] { return answered->load() == 1; }));
            TakeQueuedCreates(*app, "ui_test create from a job");
        }
        const std::string mainPane = g_ui.focusedPaneId;
        IM_CHECK(DispatchWhileFramesRun(ctx, *app, "pane.duplicate", nlohmann::json::object()).Ok);
        IM_CHECK(YieldUntil(ctx, [app, &start] { return app->LatchPendingActionTarget().PaneId != start.PaneId; }));
        const std::string other = g_ui.focusedPaneId;
        {
            PendingActionTarget own = start;
            own.BackendKey = "ui_test own site"; // both panes are on one tracker: this tells their queues apart
            const LuaRunTargetScope run(own);
            const std::vector<CachedTicket> tickets = app->LuaGetActiveTicketsBind();
            IM_CHECK_NO_RET(!tickets.empty());
            IM_CHECK_NO_RET(!tickets.empty() && tickets.front().EditTarget.PaneId == start.PaneId);
            // A job that this run starts belongs to the same pane, although it runs later, on a worker, and another
            // pane is focused. Its create goes to that pane too.
            const ScopedScriptFile job(*app, kScript);
            job.Write("local r, e = smatchet.create_issue({summary = 'ui_test job pane', offline = true})\n"
                      "log_info('ui_test job pane ' .. tostring(r ~= nil and r.ok))");
            IM_CHECK_NO_RET(app->ApproveLuaScript(kScript).has_value());
            const std::shared_ptr<std::atomic<int>> kept = CountLogLines(*app, "ui_test job pane true");
            app->RunFlatScriptAsync(kScript);
            IM_CHECK_NO_RET(YieldUntil(ctx, [&kept] { return kept->load() == 1; }));
            const std::vector<std::string> fromJob = TakeQueuedCreates(*app, "ui_test job pane");
            IM_CHECK_NO_RET(fromJob == std::vector<std::string>(1, own.BackendKey));
        }
        {
            PendingActionTarget gone = start;
            ++gone.BackendGeneration; // the pane has switched tracker since
            const LuaRunTargetScope run(gone);
            IM_CHECK_NO_RET(app->LuaGetActiveTicketsBind().empty());
            IM_CHECK_NO_RET(RunLua(*app, "local r, e = smatchet.create_issue({summary = 'x', offline = true})\n"
                                         "assert(r == nil and e:find('switched tracker'), tostring(e))"));
        }
        nlohmann::json close = nlohmann::json::object();
        close["id"] = other;
        IM_CHECK_NO_RET(DispatchWhileFramesRun(ctx, *app, "pane.close", close).Ok);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&mainPane] { return g_ui.focusedPaneId == mainPane; }));
    };
}

} // namespace

extern "C" void SmatchetRegisterLuaScriptingTests(ImGuiTestEngine* engine) {
    RegisterRunKeepsNewerFile(engine);
    RegisterConflictAsks(engine);
    RegisterCleanRunLeavesBytes(engine);
    RegisterMissingFileCanBeSaved(engine);
    RegisterVanishedFileKeepsEdits(engine);
    RegisterConsoleTakesWorkerLines(engine);
    RegisterConsoleOutlivesItsWindow(engine);
    RegisterCellCallbackInvalidatesCache(engine);
    RegisterSnippetToolsStayOut(engine);
    RegisterReplayedToolsStayOut(engine);
    RegisterGlobalActionCommand(engine);
    RegisterDrawOnlyInAFrame(engine);
    RegisterCreateRefusedHere(engine);
    RegisterSandboxHasItsOwnGlobals(engine);
    RegisterIconMapStaysLocal(engine);
    RegisterCutOffLetterIsDrawn(engine);
    RegisterStartupActionIsACommand(engine);
    RegisterReloadDropsRemoved(engine);
    RegisterHooksErrorShown(engine);
    RegisterRunKeepsItsPane(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS && SMATCHET_WITH_LUA_AUTOMATION
