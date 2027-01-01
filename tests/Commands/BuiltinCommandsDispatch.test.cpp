// TEST_COVERAGE_GAP_MAP.md Tier 3 (commands-invocation-harness.md Slice 1) — table-driven
// dispatch-layer harness over EVERY registered builtin command. The 24 Builtin/
// BuiltinCommands_*.cpp TUs were compiled into no test target because their registration
// hooks take the AppController god-object; this target links the full-core static archive
// (SmatchetCore_PosixCheck) instead, constructs a real (cheap, headless) AppController,
// and registers all builtins for real — so every command TABLE (names, categories,
// aliases, ParamSpecs, Destructive flags) is exercised, while the matrices below stay
// strictly on the CommandRegistry::Dispatch pre-handler pipeline (unknown-command,
// required/coercion validation, destructive-confirm gate). No app-mutating handler body
// runs in this slice. Matrices are machine-enumerated from reg.All(), so commands added
// tomorrow are covered automatically. Characterization tests — they pin CURRENT behaviour.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "../../Source/Core/src/Commands/Builtin/BuiltinCommands_Internal.h" // the edit-burst pass-budget seam

#include "AppController.h"
#include "Commands/BuiltinCommands.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/Scenarios/IScenario.h"
#include "Commands/Scenarios/SmatchetScenarioRegistry.h"
#include "Commands/ViewCommands.h"
#include "ConfigManager.h"        // dump_self path test pins the user-data join
#include "Diagnostics/SelfDump.h" // dump_self path test installs a stub provider
#include "Logger.h"               // debug.log_tail round-trip drives the Logger ring directly
#include "SmatchetUiSession.h"    // g_ui.queuedFieldEdits
#include "ToolbarConfig.h"        // toolbar-defaults-resolve test
#include "Ui/ScreenshotRequest.h"
#include "../support/TestEnvGuard.h"
#include "Views.h"

#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <set>
#include <string>
#include <thread>
#include <vector>

using smatchet::cmd::Command;
using smatchet::cmd::CommandContext;
using smatchet::cmd::CommandRegistry;
using smatchet::cmd::CommandResult;
using smatchet::cmd::CommandSource;
using smatchet::cmd::ErrorCode;
using smatchet::cmd::ParamSpec;
using smatchet::cmd::ParamType;

namespace {

// One registry over a real (headless) AppController per test case. Registration itself
// is the first assertion: CommandRegistry::Register throws on a duplicate name, so a
// collision anywhere across the 24 builtin TUs fails construction loudly.
// A controller that is never initialized counts every thread as a worker; OnUi makes this one the UI thread.
struct ThreadChosenApp : AppController {
    std::thread::id Ui;
    bool IsOnUiThread() const override { return std::this_thread::get_id() == Ui; }
};

struct BuiltinsFixture {
    ThreadChosenApp App;
    CommandRegistry Reg;
    CommandContext Ctx;

    BuiltinsFixture() {
        smatchet::cmd::RegisterBuiltinCommands(Reg, App);
        Ctx.ScenarioHost = &App;
        Ctx.Threading = &App;
        Ctx.Source = CommandSource::Cli; // automation source — destructive gate armed
    }
};

// Dispatch from a worker, as MCP does, while this thread acts as the UI thread and drains what the handler posts.
CommandResult DispatchFromWorker(BuiltinsFixture& fx, const std::string& name, const nlohmann::json& args,
                                 const CommandContext& ctx) {
    std::atomic<bool> done{false};
    CommandResult result = CommandResult::Failure(ErrorCode::HandlerError, "not run");
    std::thread worker([&] {
        result = fx.Reg.Dispatch(name, args, ctx);
        done.store(true);
    });
    for (int i = 0; i < 5000 && !done.load(); ++i) {
        fx.App.mainThreadDispatcher.Drain();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!done.load()) { // break the promise the worker waits on, so the join cannot hang
        fx.App.mainThreadDispatcher.BeginShutdown();
        fx.App.mainThreadDispatcher.Drain();
    }
    worker.join();
    return result;
}

const ParamSpec* FirstRequired(const Command& c) {
    for (const ParamSpec& p : c.Params) {
        if (p.Required) {
            return &p;
        }
    }
    return nullptr;
}

} // namespace

TEST_CASE("builtins — registration inventory invariants over every command table") {
    BuiltinsFixture fx;
    const std::vector<Command> all = fx.Reg.All();

    // Floor, not exact count: new commands must not break the harness, vanishing
    // categories must. 88 registered at the time this slice landed.
    CHECK(all.size() >= 80);

    std::set<std::string> categories;
    std::set<std::string> names;
    for (const Command& c : all) {
        CAPTURE(c.Name);
        CHECK_FALSE(c.Name.empty());
        CHECK_FALSE(c.Category.empty());
        // Category contract: every registered name is dotted and the category is the
        // first dotted segment (the palette/MCP/CLI grouping rule). The last dotless
        // name (`notifications`) was renamed to `view.toggle.notifications`; the bare
        // form lives on only as an alias, so a dotless CANONICAL name is a regression.
        CHECK(c.Name.find('.') != std::string::npos);
        if (c.Name.find('.') != std::string::npos) {
            CHECK(c.Name.rfind(c.Category + ".", 0) == 0);
        }
        CHECK_FALSE(c.Summary.empty());
        CHECK(names.insert(c.Name).second); // All() itself must not carry duplicates
        categories.insert(c.Category);

        std::set<std::string> paramNames;
        for (const ParamSpec& p : c.Params) {
            CAPTURE(p.Name);
            CHECK_FALSE(p.Name.empty());
            CHECK(paramNames.insert(p.Name).second); // no duplicate param names
        }
    }

    // The category floor is the FULL category set at the time this slice landed — a
    // bucket TU that silently stops registering is exactly the regression class this
    // harness exists for. New categories may appear; these must persist.
    for (const char* expected :
         {"app", "attach", "automation", "bug", "commands", "config", "debug", "fields", "grid", "offline", "perf",
          "scenario", "sync", "ticket", "tickets", "ui", "ui_test", "users", "view"}) {
        CAPTURE(expected);
        CHECK(categories.count(expected) == 1);
    }

    // Alias contract: every alias resolves back to its canonical command.
    for (const Command& c : all) {
        for (const std::string& alias : c.Aliases) {
            CAPTURE(c.Name);
            CAPTURE(alias);
            const Command* resolved = fx.Reg.FindLocked(alias);
            REQUIRE(resolved != nullptr);
            CHECK(resolved->Name == c.Name);
        }
    }
}

TEST_CASE("registry — Contains is alias-aware and mirrors FindLocked existence (BACKLOG N3)") {
    BuiltinsFixture fx;

    // Contains must agree with FindLocked's existence result for every canonical name AND
    // every alias. This is the invariant the MCP tools/call dispatch relies on after moving
    // its existence check off the FindLocked-pointer footgun: a legacy tool name registered
    // as an alias must still route to the registry, not fall through to a fallback handler.
    for (const Command& c : fx.Reg.All()) {
        CAPTURE(c.Name);
        CHECK(fx.Reg.Contains(c.Name));
        CHECK(fx.Reg.HasExact(c.Name)); // canonical names are also exact hits
        for (const std::string& alias : c.Aliases) {
            CAPTURE(alias);
            CHECK(fx.Reg.Contains(alias));       // alias-aware — the whole point
            CHECK_FALSE(fx.Reg.HasExact(alias)); // distinct from HasExact, which is exact-only
        }
    }

    // Pin the concrete legacy-MCP aliases the migration must not regress.
    CHECK(fx.Reg.Contains("list_active_tickets"));
    CHECK(fx.Reg.Contains("search_active_tickets"));

    // Misses: an unregistered name resolves to neither.
    CHECK_FALSE(fx.Reg.Contains("nope.not.a.command"));
    CHECK_FALSE(fx.Reg.Contains(""));
    CHECK_FALSE(fx.Reg.HasExact("nope.not.a.command"));
}

TEST_CASE("toolbar defaults — every default button targets a real command (no dead icons)") {
    BuiltinsFixture fx;
    // Handled in the UI layer (SmatchetToolbarUi::DispatchButton), never via the registry.
    const std::set<std::string> uiPseudo = {"ui.command_palette", "ui.settings", "ui.toolbar_customize"};

    const ToolbarConfig cfg = ToolbarConfig::Default();
    bool sawViews = false;
    for (const ToolbarButton& b : cfg.Buttons) {
        if (b.Kind != ToolbarButtonKind::Command) {
            continue;
        }
        CAPTURE(b.Tooltip);
        CAPTURE(b.CommandId);
        if (uiPseudo.count(b.CommandId) == 0) {
            // A typo'd / renamed id renders the button permanently disabled (ButtonEnabled).
            CHECK(fx.Reg.HasExact(b.CommandId));
        }
        if (b.Tooltip == "Views") {
            sawViews = true;
            // The Views icon must OPEN a window: a view.toggle.* reveal, not data-only view.list.
            CHECK(b.CommandId.rfind("view.toggle.", 0) == 0);
        }
    }
    CHECK(sawViews);
}

TEST_CASE("builtins — every command with a required param rejects {} before its handler") {
    BuiltinsFixture fx;
    int exercised = 0;
    for (const Command& c : fx.Reg.All()) {
        const ParamSpec* req = FirstRequired(c);
        if (req == nullptr) {
            continue;
        }
        CAPTURE(c.Name);
        const CommandResult r = fx.Reg.Dispatch(c.Name, nlohmann::json::object(), fx.Ctx);
        CHECK_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::MissingRequiredArg);
        // The failure names a real parameter of this command (the first required one in
        // declaration order — pinned so error UX stays stable).
        REQUIRE(r.Error.Details != nullptr);
        CHECK((*r.Error.Details)["param"].get<std::string>() == FirstRequired(c)->Name);
        ++exercised;
    }
    CHECK(exercised >= 25); // 28 at the time this slice landed
}

TEST_CASE("builtins — wrong-typed first param is a ValidationError before any handler") {
    BuiltinsFixture fx;
    int exercised = 0;
    for (const Command& c : fx.Reg.All()) {
        if (c.Params.empty() || c.Params.front().Type == ParamType::Json) {
            continue; // Json params accept arbitrary shapes by design
        }
        const ParamSpec& first = c.Params.front();
        CAPTURE(c.Name);
        CAPTURE(first.Name);
        // A JSON array fails coercion for String, Int, Number, and Bool alike — the
        // universal wrong-typed probe. Validation walks Params in order, so a present
        // first param that fails coercion errors deterministically regardless of any
        // later required params.
        const nlohmann::json args = {{first.Name, nlohmann::json::array()}};
        const CommandResult r = fx.Reg.Dispatch(c.Name, args, fx.Ctx);
        CHECK_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::ValidationError);
        REQUIRE(r.Error.Details != nullptr);
        CHECK((*r.Error.Details)["param"].get<std::string>() == first.Name);
        ++exercised;
    }
    CHECK(exercised >= 30);
}

TEST_CASE("builtins: a list argument that is no list is a ValidationError, and commands.list marks list arguments") {
    BuiltinsFixture fx;
    const CommandResult listed = fx.Reg.Dispatch("commands.list", {{"full", true}, {"limit", 500}}, fx.Ctx);
    REQUIRE(listed.Ok);
    int exercised = 0;
    for (const nlohmann::json& command : (*listed.Data)["items"]) {
        for (const nlohmann::json& param : command["params"]) {
            const std::string name = command["name"].get<std::string>();
            CAPTURE(name);
            CAPTURE(param.dump());
            const std::vector<Command> all = fx.Reg.All();
            const auto cmd = std::find_if(all.begin(), all.end(), [&](const Command& c) { return c.Name == name; });
            REQUIRE(cmd != all.end());
            const auto spec = std::find_if(cmd->Params.begin(), cmd->Params.end(),
                                           [&](const ParamSpec& p) { return p.Name == param["name"]; });
            REQUIRE(spec != cmd->Params.end());
            CHECK(param.value("array", false) == spec->JsonArray);
            if (!spec->JsonArray) {
                continue;
            }
            CHECK(param["type"] == "json"); // readers of the listing know this name
            nlohmann::json args = nlohmann::json::object();
            for (const ParamSpec& p : cmd->Params) {
                if (p.Required) {
                    args[p.Name] = p.Type == ParamType::Json ? nlohmann::json::array() : nlohmann::json("x");
                }
            }
            args[spec->Name] = {{"key", "x"}};
            const CommandResult r = fx.Reg.Dispatch(name, args, fx.Ctx);
            REQUIRE_FALSE(r.Ok);
            CHECK(r.Error.Code == ErrorCode::ValidationError);
            REQUIRE(r.Error.Details != nullptr);
            CHECK((*r.Error.Details)["param"] == spec->Name);
            ++exercised;
        }
    }
    CHECK(exercised >= 3);
}

TEST_CASE("builtins — destructive-confirm gate fires for automation sources") {
    BuiltinsFixture fx;
    int gateChecked = 0;
    int validationFirst = 0;
    for (const Command& c : fx.Reg.All()) {
        if (!c.Destructive) {
            continue;
        }
        CAPTURE(c.Name);
        const CommandResult r = fx.Reg.Dispatch(c.Name, nlohmann::json::object(), fx.Ctx);
        CHECK_FALSE(r.Ok); // unconfirmed destructive from CLI must never reach the handler
        if (FirstRequired(c) == nullptr) {
            // No required params → validation passes → the confirm gate is the stopper.
            CHECK(r.Error.Code == ErrorCode::ConfirmRequired);
            ++gateChecked;
        } else {
            // Characterization: validation runs BEFORE the destructive gate, so missing
            // args surface first (better UX; the gate still holds once args validate).
            CHECK(r.Error.Code == ErrorCode::MissingRequiredArg);
            ++validationFirst;
        }
    }
    CHECK(gateChecked + validationFirst >= 3); // the registry carries real destructive commands
}

TEST_CASE("builtins — an integer beyond the handler's int is refused, not wrapped") {
    BuiltinsFixture fx;
    Views views;
    smatchet::cmd::RegisterViewCommands(fx.App, views); // view.list and its siblings, into the app's own registry
    std::vector<Command> all = fx.Reg.All();
    const std::vector<Command> viewCommands = fx.App.Commands().ByCategory("view");
    REQUIRE(
        std::any_of(viewCommands.begin(), viewCommands.end(), [](const Command& c) { return c.Name == "view.list"; }));
    all.insert(all.end(), viewCommands.begin(), viewCommands.end());

    constexpr long long kIntMin = (std::numeric_limits<int>::min)();
    constexpr long long kIntMax = (std::numeric_limits<int>::max)();
    int checked = 0;
    for (const Command& c : all) {
        for (const ParamSpec& p : c.Params) {
            if (p.Type != ParamType::Int || (c.Name == "ticket.revert_bulk" && p.Name == "jobId")) {
                continue; // jobId is read as a 64-bit number
            }
            CAPTURE(c.Name);
            CAPTURE(p.Name);
            REQUIRE(p.MinInt);
            REQUIRE(p.MaxInt);
            CHECK(*p.MinInt >= kIntMin);
            CHECK(*p.MaxInt <= kIntMax);
            ++checked;
        }
    }
    CHECK(checked >= 20);

    // 2^32 + 1 used to arrive as 1, and an offset of 2^32 as 0.
    const CommandResult limit = fx.Reg.Dispatch("commands.list", {{"limit", 4294967297LL}}, fx.Ctx);
    CHECK(limit.Error.Code == ErrorCode::ValidationError);
    const CommandResult offset = fx.Reg.Dispatch("commands.list", {{"offset", 4294967296LL}}, fx.Ctx);
    CHECK(offset.Error.Code == ErrorCode::ValidationError);
    const CommandResult view = fx.App.Commands().Dispatch("view.list", {{"limit", 4294967297LL}}, fx.Ctx);
    CHECK(view.Error.Code == ErrorCode::ValidationError);
    // The ends of the range still reach the handler, which clamps them.
    CHECK(fx.Reg.Dispatch("commands.list", {{"limit", kIntMax}, {"offset", kIntMin}}, fx.Ctx).Ok);
}

TEST_CASE("builtins — unknown command gets fuzzy suggestions, never a handler") {
    BuiltinsFixture fx;
    const CommandResult r = fx.Reg.Dispatch("tickets.list_actve", nlohmann::json::object(), fx.Ctx);
    CHECK_FALSE(r.Ok);
    CHECK(r.Error.Code == ErrorCode::UnknownCommand);
    CHECK_FALSE(r.Error.Message.empty());
}

TEST_CASE("builtins — ByCategory partitions the full registry") {
    BuiltinsFixture fx;
    const std::vector<Command> all = fx.Reg.All();
    std::set<std::string> categories;
    for (const Command& c : all) {
        categories.insert(c.Category);
    }
    std::size_t sum = 0;
    for (const std::string& cat : categories) {
        sum += fx.Reg.ByCategory(cat).size();
    }
    CHECK(sum == all.size());
}

TEST_CASE("builtins — debug.log_tail round-trips a breadcrumb through the Logger ring") {
    // Unlike the matrices above, this DOES run a handler body: debug.log_tail is
    // read-only (a snapshot of the in-memory ring) so it is safe to dispatch here,
    // and running it is the only way to cover the command end-to-end — the pure
    // selection rules live in SmatchetTests/Core/LogTailSelect.test.cpp.
    BuiltinsFixture fx;
    Logger::Instance().Clear();
    Logger::Instance().SetMinLevel(LogLevel::Trace);

    const CommandResult wrote =
        fx.Reg.Dispatch("debug.log", nlohmann::json{{"level", "warn"}, {"message", "dispatch-harness-canary"}}, fx.Ctx);
    REQUIRE(wrote.Ok);

    const CommandResult r =
        fx.Reg.Dispatch("debug.log_tail", nlohmann::json{{"contains", "dispatch-harness-canary"}}, fx.Ctx);
    REQUIRE(r.Ok);
    REQUIRE(r.Data != nullptr);
    REQUIRE(r.Data->contains("lines"));
    REQUIRE((*r.Data)["lines"].is_array());
    REQUIRE((*r.Data)["lines"].size() == 1);
    CHECK((*r.Data)["lines"][0]["message"].get<std::string>().find("dispatch-harness-canary") != std::string::npos);
    // Lowercase on purpose: the level string round-trips into the minLevel enum, so
    // an agent can feed a returned level straight back as a filter.
    CHECK((*r.Data)["lines"][0]["level"].get<std::string>() == std::string("warn"));
    CHECK((*r.Data)["returned"].get<long long>() == 1);
    CHECK((*r.Data)["totalMatched"].get<long long>() == 1);
    CHECK_FALSE((*r.Data)["truncated"].get<bool>());

    Logger::Instance().Clear();
}

TEST_CASE("builtins — debug.log_tail rejects an out-of-range line count at the validator") {
    // The ParamSpec bounds are the primary gate (ClampLogTailLines is the in-handler
    // net), so an over-ceiling request must surface as a ValidationError naming the
    // bound rather than silently returning the maximum.
    BuiltinsFixture fx;
    const CommandResult tooMany = fx.Reg.Dispatch("debug.log_tail", nlohmann::json{{"lines", 100000}}, fx.Ctx);
    CHECK_FALSE(tooMany.Ok);
    CHECK(tooMany.Error.Code == ErrorCode::ValidationError);

    const CommandResult tooFew = fx.Reg.Dispatch("debug.log_tail", nlohmann::json{{"lines", 0}}, fx.Ctx);
    CHECK_FALSE(tooFew.Ok);
    CHECK(tooFew.Error.Code == ErrorCode::ValidationError);
}

// The handler reads `seconds` as int: 2^32 + 1 used to be logged as one second.
TEST_CASE("builtins — ticket.add_worklog rejects seconds beyond int's range at the validator") {
    BuiltinsFixture fx;
    const auto dispatch = [&fx](long long seconds) {
        return fx.Reg.Dispatch("ticket.add_worklog", {{"id", "PROJ-1"}, {"seconds", seconds}}, fx.Ctx).Error.Code;
    };
    CHECK(dispatch(4294967297LL) == ErrorCode::ValidationError);
    CHECK(dispatch(2147483648LL) == ErrorCode::ValidationError);
    CHECK(dispatch(2147483647LL) == ErrorCode::ConfirmRequired); // past the validator; unconfirmed, so nothing runs
}

TEST_CASE("builtins — debug.dump_self reports the capability as absent with no provider installed") {
    // The POSIX gate installs no writer (the Win32 one lives in Source/Standalone), so
    // this target exercises the not-available branch: a host without a provider must
    // report {wrote:false, available:false} as a FACT, not fail the command — an agent
    // keys its procdump fallback on that, and a Failure would look like a broken app.
    BuiltinsFixture fx;
    const CommandResult r = fx.Reg.Dispatch("debug.dump_self", nlohmann::json::object(), fx.Ctx);
    REQUIRE(r.Ok);
    CHECK_FALSE((*r.Data)["wrote"].get<bool>());
    CHECK_FALSE((*r.Data)["available"].get<bool>());
    CHECK_FALSE((*r.Data)["reason"].get<std::string>().empty());
}

TEST_CASE("builtins — the self-dump help names the triage script where a host checkout has it") {
    BuiltinsFixture fx;
    const std::string script = "agent-layer/agents/scripts/core/dump-triage.sh";
    const Command* dumpSelf = fx.Reg.FindLocked("debug.dump_self");
    REQUIRE(dumpSelf != nullptr);
    CHECK(dumpSelf->Description.find(script) != std::string::npos);

    const CommandResult r = fx.Reg.Dispatch("debug.thread_dump", nlohmann::json::object(), fx.Ctx);
    REQUIRE(r.Ok);
    CHECK((*r.Data)["note"].get<std::string>().find(script) != std::string::npos);
}

TEST_CASE("builtins — debug.dump_self writes outside the crash dir, so it cannot evict crash dumps") {
    // CrashSink rotates <userData>crashes/ to the 5 newest *.dmp. If on-demand captures
    // landed there, five diagnostic dumps would silently evict every archived
    // crash-<ts>.dmp the next-launch reporter depends on. Pin the separation, and pin
    // that the join produces no doubled separator (GetUserDataDirectory already ends
    // in one — every other caller relies on that).
    BuiltinsFixture fx;
    const std::string tmpBase = std::string("/tmp/smatchet-dumpself-test/");
    ConfigManager::SetUserDataDirectory(tmpBase);

    static std::string s_captured;
    s_captured.clear();
    smatchet::diagnostics::SetSelfDumpProvider([](const char* absPath, std::string&) -> bool {
        s_captured = absPath;
        return true;
    });

    const CommandResult r = fx.Reg.Dispatch("debug.dump_self", nlohmann::json::object(), fx.Ctx);
    REQUIRE(r.Ok);
    CHECK((*r.Data)["wrote"].get<bool>());
    const std::string path = (*r.Data)["path"].get<std::string>();
    CHECK(path == s_captured); // the reported path is the one the writer was handed
    CHECK(path.find("agent-dumps/") != std::string::npos);
    CHECK(path.find("crashes/") == std::string::npos);
    CHECK(path.find("//") == std::string::npos); // no doubled separator from the join

    smatchet::diagnostics::SetSelfDumpProvider(nullptr);
    ConfigManager::SetUserDataDirectory("");
}

TEST_CASE("builtins — debug.log_tail names its timestamp as monotonic, not wall clock") {
    // Logger stamps entries from steady_clock, so the value orders entries but does not
    // correlate with anything wall-clock — including the epoch-ms in a dump filename.
    // The key name is the only thing carrying that warning to a caller, so pin it.
    BuiltinsFixture fx;
    Logger::Instance().Clear();
    Logger::Instance().SetMinLevel(LogLevel::Trace);
    REQUIRE(fx.Reg.Dispatch("debug.log", nlohmann::json{{"message", "clock-shape-canary"}}, fx.Ctx).Ok);

    const CommandResult r =
        fx.Reg.Dispatch("debug.log_tail", nlohmann::json{{"contains", "clock-shape-canary"}}, fx.Ctx);
    REQUIRE(r.Ok);
    REQUIRE((*r.Data)["lines"].size() == 1);
    CHECK((*r.Data)["lines"][0].contains("tsMonotonic"));
    CHECK_FALSE((*r.Data)["lines"][0].contains("ts")); // the ambiguous name must not come back
    Logger::Instance().Clear();
}

TEST_CASE("builtins — debug.dump_self is a non-destructive, dry-runnable, non-idempotent writer") {
    // Shape assertions: it writes a file so it is not Idempotent, but it only writes
    // into the app's own crash dir from a fixed name, so it must NOT be Destructive —
    // arming the confirm gate would block the automation source that needs it during a
    // hang. debug.window.screenshot sets the same combination.
    BuiltinsFixture fx;
    const Command* c = fx.Reg.FindLocked("debug.dump_self");
    REQUIRE(c != nullptr);
    CHECK(c->Category == "debug");
    CHECK_FALSE(c->Destructive);
    CHECK_FALSE(c->Idempotent);
    CHECK(c->DryRunSupported);
    CHECK(c->Params.empty()); // no caller-supplied path == no path-injection surface
}

TEST_CASE("builtins — issue.quick_create.open registers as a non-destructive opener") {
    // quick-create-issue-unreal-context plan: the popup opener must reach every
    // front-end from one registration (palette/CLI/MCP/Lua/Unreal console) and is
    // read-only until the user submits — Destructive would wrongly arm the confirm
    // gate for automation sources. Handler body (UI-thread flag write) is not run
    // here, matching this harness's dispatch-layer-only contract.
    BuiltinsFixture fx;
    const Command* c = fx.Reg.FindLocked("issue.quick_create.open");
    REQUIRE(c != nullptr);
    CHECK(c->Category == "issue");
    CHECK_FALSE(c->Destructive);
    CHECK(c->Idempotent);
    CHECK(c->AsyncSafe);
}

TEST_CASE("builtins — debug.lua_eval runs on the UI thread, never on the dispatching worker") {
    // The snippet runs on the UI-thread-owned main Lua state, while MCP and automation
    // workers dispatch this command too. Dispatched from a worker, the handler must wait
    // for the UI thread to drain it; it must never complete on the worker by itself.
    BuiltinsFixture fx;
    CommandContext ctx = fx.Ctx;
    ctx.ConfirmedDestructive = true;
    std::atomic<bool> done{false};
    CommandResult result = CommandResult::Failure(ErrorCode::HandlerError, "not run");
    std::thread worker([&fx, &ctx, &done, &result] {
        result = fx.Reg.Dispatch("debug.lua_eval", nlohmann::json{{"code", "return 1"}}, ctx);
        done.store(true);
    });

    // The handler must post its body to the UI-thread queue and wait there: wait (bounded)
    // for that post, then confirm nothing finished while no one drained it.
    for (int i = 0; i < 1000 && fx.App.mainThreadDispatcher.QueueLen() == 0 && !done.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(fx.App.mainThreadDispatcher.QueueLen() >= 1);
    CHECK_FALSE(done.load());

    // Act as the UI thread: drain until the worker's result arrives (bounded).
    for (int i = 0; i < 1000 && !done.load(); ++i) {
        fx.App.mainThreadDispatcher.Drain();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const bool finishedInTime = done.load();
    if (!finishedInTime) {
        // Release the worker before failing: shutdown runs or discards its task, which breaks the
        // promise it waits on, so the join below cannot hang and no joinable thread outlives the test.
        fx.App.mainThreadDispatcher.BeginShutdown();
        fx.App.mainThreadDispatcher.Drain();
    }
    worker.join();
    REQUIRE(finishedInTime);
    // The body itself ran on the UI thread: a Lua build evaluates the snippet, a Lua-less
    // build reports the feature as absent — never a dispatch-shutdown error.
    CHECK((result.Ok || result.Error.Message.find("Lua") != std::string::npos));
}

TEST_CASE("builtins — diagnostics and test commands are marked developer-only, user commands are not (#2851)") {
    BuiltinsFixture fx;
    const std::vector<Command> all = fx.Reg.All();
    REQUIRE_FALSE(all.empty());
    std::size_t marked = 0;
    for (const Command& c : all) {
        CAPTURE(c.Name);
        const bool developer = c.Category == "debug" || c.Category == "scenario" || c.Category == "ui_test" ||
                               c.Category == "ai" || (c.Category == "perf" && c.Name != "perf.toggle_panel") ||
                               c.Name == "app.dock_debug.toggle";
        CHECK(c.DeveloperOnly == developer);
        marked += c.DeveloperOnly ? 1U : 0U;
    }
    CHECK(marked > 0U);
}

TEST_CASE("builtins — debug.grid.edit-burst times every edit it was asked for, from a worker and on the UI thread") {
    BuiltinsFixture fx;
    fx.App.Ui = std::this_thread::get_id();
    const auto checkAnswer = [](const CommandResult& r, int count) {
        REQUIRE(r.Ok);
        REQUIRE(r.Data);
        const nlohmann::json& d = *r.Data;
        CHECK(d.value("iterations", -1) == count);
        CHECK(d.value("issue", std::string()) == "SMATCHET-PERF-1");
        CHECK(d.value("field", std::string()) == "summary");
        for (const char* key : {"wall_clock_ms", "per_event_mean_ms", "per_event_p50_ms", "per_event_p95_ms",
                                "per_event_p99_ms", "per_event_max_ms"}) {
            CAPTURE(key);
            REQUIRE(d.contains(key));
            CHECK(d[key].is_number());
            CHECK(d[key].get<double>() >= 0.0);
        }
        CHECK(d["per_event_p50_ms"].get<double>() <= d["per_event_max_ms"].get<double>());
        CHECK(d["per_event_p99_ms"].get<double>() <= d["per_event_max_ms"].get<double>());
        CHECK_FALSE(d.contains("truncated"));
    };
    checkAnswer(DispatchFromWorker(fx, "debug.grid.edit-burst", nlohmann::json{{"count", 40}}, fx.Ctx), 40);
    checkAnswer(fx.Reg.Dispatch("debug.grid.edit-burst", nlohmann::json{{"count", 7}}, fx.Ctx), 7);
    checkAnswer(fx.Reg.Dispatch("debug.grid.edit-burst", nlohmann::json{{"count", 0}}, fx.Ctx), 1);
    for (int i = 0; i < 50; ++i) { // the commits end on workers and report back
        fx.App.mainThreadDispatcher.Drain();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

TEST_CASE("builtins — debug.grid.edit-burst is for the person at this computer only") {
    BuiltinsFixture fx;
    fx.App.Ui = std::this_thread::get_id();
    const std::vector<Command> all = fx.Reg.All();
    const auto it =
        std::find_if(all.begin(), all.end(), [](const Command& c) { return c.Name == "debug.grid.edit-burst"; });
    REQUIRE(it != all.end());
    CHECK(it->LocalUserOnly);
    CHECK(it->DeveloperOnly);
    const auto dispatch = [&](CommandSource source, bool fromLocalCommandLine) {
        CommandContext ctx = fx.Ctx;
        ctx.Source = source;
        ctx.FromLocalCommandLine = fromLocalCommandLine;
        return DispatchFromWorker(fx, "debug.grid.edit-burst", nlohmann::json{{"count", 3}}, ctx);
    };
    for (const CommandSource remote : {CommandSource::Mcp, CommandSource::Lua}) {
        const CommandResult refused = dispatch(remote, false);
        REQUIRE_FALSE(refused.Ok);
        CHECK(refused.Error.Code == ErrorCode::Forbidden);
    }
    CHECK(dispatch(CommandSource::Mcp, true).Ok); // the instance the user's own command line started
    CHECK(dispatch(CommandSource::Cli, false).Ok);
    CHECK(dispatch(CommandSource::Internal, false).Ok); // the cell-edit-burst scenario

    // The scenario runs the command as Internal, so it carries the same rule itself.
    smatchet::cmd::RegisterAllScenarios(fx.App.Scenarios());
    for (const CommandSource remote : {CommandSource::Mcp, CommandSource::Lua}) {
        CommandContext ctx = fx.Ctx;
        ctx.Source = remote;
        ctx.ConfirmedDestructive = true;
        const CommandResult refused =
            DispatchFromWorker(fx, "scenario.run", nlohmann::json{{"name", "cell-edit-burst"}, {"count", 3}}, ctx);
        REQUIRE_FALSE(refused.Ok);
        CHECK(refused.Error.Code == ErrorCode::Forbidden);
    }
}

TEST_CASE("builtins — debug.grid.edit-burst on the UI thread stops at its time limit") {
    BuiltinsFixture fx;
    fx.App.Ui = std::this_thread::get_id();
    const auto start = std::chrono::steady_clock::now();
    const CommandResult r = fx.Reg.Dispatch("debug.grid.edit-burst", nlohmann::json{{"count", 100000}}, fx.Ctx);
    const auto took = std::chrono::steady_clock::now() - start;
    REQUIRE(r.Ok);
    REQUIRE(r.Data);
    CHECK(r.Data->value("truncated", false));
    CHECK(r.Data->value("requested", -1) == 100000);
    CHECK(r.Data->value("iterations", -1) >= 1);
    CHECK(r.Data->value("iterations", -1) < 100000);
    CHECK(r.Data->value("wall_clock_ms", 0.0) < 1000.0); // the limit is 50 ms; this leaves a loaded machine room
    CHECK(took < std::chrono::seconds(5));
    for (int i = 0; i < 50; ++i) { // the commits end on workers and report back
        fx.App.mainThreadDispatcher.Drain();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

TEST_CASE("builtins — debug.grid.edit-burst leaves an edit that is waiting in the grid alone") {
    struct QueueGuard {
        ~QueueGuard() { g_ui.queuedFieldEdits.clear(); }
    };
    BuiltinsFixture fx;
    fx.App.Ui = std::this_thread::get_id();
    const QueueGuard guard;
    PendingFieldEdit waiting;
    waiting.IssueId = "PROJ-7";
    TrackerField summary;
    summary.Id = "summary";
    waiting.Field = summary;
    waiting.Values = std::vector<std::string>{"typed by the user"};
    g_ui.queuedFieldEdits.push_back(waiting);

    const CommandResult onUi = fx.Reg.Dispatch("debug.grid.edit-burst", nlohmann::json{{"count", 5}}, fx.Ctx);
    CHECK_FALSE(onUi.Ok);
    const CommandResult fromWorker =
        DispatchFromWorker(fx, "debug.grid.edit-burst", nlohmann::json{{"count", 5}}, fx.Ctx);
    CHECK_FALSE(fromWorker.Ok);
    // Nor is it taken for the command's own when the command is given the same issue: it has no pane yet.
    const CommandResult sameIssue =
        fx.Reg.Dispatch("debug.grid.edit-burst", nlohmann::json{{"count", 5}, {"issue", "PROJ-7"}}, fx.Ctx);
    CHECK_FALSE(sameIssue.Ok);
    REQUIRE(g_ui.queuedFieldEdits.size() == 1U);
    CHECK(g_ui.queuedFieldEdits.front().IssueId == "PROJ-7");
}

TEST_CASE("builtins — debug.grid.edit-burst gives the frame back between passes") {
    struct BudgetGuard {
        explicit BudgetGuard(std::int64_t us) { smatchet::cmd::SetGridEditBurstPassBudgetForTests(us); }
        ~BudgetGuard() { smatchet::cmd::SetGridEditBurstPassBudgetForTests(-1); }
    };
    BuiltinsFixture fx;
    fx.App.Ui = std::this_thread::get_id();
    const BudgetGuard oneEditAPass(0);
    const nlohmann::json args{{"count", 12}};

    SUBCASE("a caller on the UI thread gets one bounded pass, and the answer says how far it got") {
        const CommandResult r = fx.Reg.Dispatch("debug.grid.edit-burst", args, fx.Ctx);
        REQUIRE(r.Ok);
        REQUIRE(r.Data);
        CHECK(r.Data->value("iterations", -1) == 1);
        CHECK(r.Data->value("truncated", false));
        CHECK(r.Data->value("requested", -1) == 12);
    }

    SUBCASE("a worker's burst waits for the next frame after each pass, and still times every edit") {
        fx.App.mainThreadDispatcher.Drain();
        std::atomic<bool> done{false};
        CommandResult result = CommandResult::Failure(ErrorCode::HandlerError, "not run");
        std::thread worker([&] {
            result = fx.Reg.Dispatch("debug.grid.edit-burst", args, fx.Ctx);
            done.store(true);
        });
        bool firstPassRan = false;
        for (int i = 0; i < 5000 && !firstPassRan; ++i) {
            fx.App.mainThreadDispatcher.Drain();
            firstPassRan = fx.App.mainThreadDispatcher.LastDrainTaskCount() > 0U;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(firstPassRan);
        // No frame is drawn here: a burst that ran in one piece would be over by now.
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK_FALSE(done.load());
        for (int i = 0; i < 5000 && !done.load(); ++i) {
            fx.App.mainThreadDispatcher.Drain();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!done.load()) { // break the promise the worker waits on, so the join cannot hang
            fx.App.mainThreadDispatcher.BeginShutdown();
            fx.App.mainThreadDispatcher.Drain();
        }
        worker.join();
        REQUIRE(result.Ok);
        REQUIRE(result.Data);
        CHECK(result.Data->value("iterations", -1) == 12);
        CHECK_FALSE(result.Data->contains("truncated"));
    }

    SUBCASE("a burst cut off by shutdown answers with the failure") {
        std::atomic<bool> done{false};
        CommandResult result = CommandResult::Success(nlohmann::json::object());
        std::thread worker([&] {
            result = fx.Reg.Dispatch("debug.grid.edit-burst", args, fx.Ctx);
            done.store(true);
        });
        for (int i = 0; i < 5000 && fx.App.mainThreadDispatcher.LastDrainTaskCount() == 0U; ++i) {
            fx.App.mainThreadDispatcher.Drain();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        fx.App.mainThreadDispatcher.BeginShutdown();
        for (int i = 0; i < 5000 && !done.load(); ++i) {
            fx.App.mainThreadDispatcher.Drain();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        worker.join();
        CHECK_FALSE(result.Ok);
    }
    for (int i = 0; i < 50; ++i) { // the commits end on workers and report back
        fx.App.mainThreadDispatcher.Drain();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

TEST_CASE("builtins — the debug Lua commands: never for an MCP client or a script, for --spawn only with the setting") {
    BuiltinsFixture fx;
    for (const char* name : {"debug.lua_eval", "debug.lua_log_test"}) {
        CAPTURE(name);
        const auto dispatch = [&](CommandSource source, bool mcpLuaAllowed, bool confirmed, bool dryRun,
                                  bool fromLocalCommandLine = false) {
            CommandContext ctx = fx.Ctx;
            ctx.Source = source;
            ctx.FromLocalCommandLine = fromLocalCommandLine;
            ctx.McpLuaAllowed = mcpLuaAllowed;
            ctx.ConfirmedDestructive = confirmed;
            ctx.DryRun = dryRun;
            return DispatchFromWorker(fx, name, nlohmann::json{{"code", "return 1"}}, ctx);
        };
        // A Lua build runs the snippet; a Lua-less build answers from the handler's own #else branch.
        const auto reachedHandler = [](const CommandResult& r) {
            return r.Ok || r.Error.Message == "Lua automation is not enabled in this build.";
        };

        for (const bool confirmed : {false, true}) {
            for (const bool dryRun : {false, true}) {
                CAPTURE(confirmed);
                CAPTURE(dryRun);
                const CommandResult r = dispatch(CommandSource::Mcp, false, confirmed, dryRun);
                REQUIRE_FALSE(r.Ok);
                CHECK(r.Error.Code == ErrorCode::HandlerError); // never ConfirmRequired: confirming cannot help
                CHECK(r.Error.Message.find("mcpAllowLuaExecution") != std::string::npos);
            }
        }
        const CommandResult unconfirmed = dispatch(CommandSource::Mcp, true, false, false);
        REQUIRE_FALSE(unconfirmed.Ok);
        CHECK(unconfirmed.Error.Code == ErrorCode::ConfirmRequired); // the setting does not replace the confirmation
        // With the setting on and a confirmation: still not for an MCP client or a script, only for the instance the
        // user's own command line started.
        const CommandResult client = dispatch(CommandSource::Mcp, true, true, false);
        REQUIRE_FALSE(client.Ok);
        CHECK(client.Error.Code == ErrorCode::Forbidden);
        const CommandResult script = dispatch(CommandSource::Lua, true, true, false);
        REQUIRE_FALSE(script.Ok);
        CHECK(script.Error.Code == ErrorCode::Forbidden);
        CHECK(reachedHandler(dispatch(CommandSource::Mcp, true, true, false, /*fromLocalCommandLine=*/true)));
        const CommandResult spawnedSettingOff = dispatch(CommandSource::Mcp, false, true, false, true);
        REQUIRE_FALSE(spawnedSettingOff.Ok);
        CHECK(spawnedSettingOff.Error.Message.find("mcpAllowLuaExecution") != std::string::npos);

        for (const CommandSource source :
             {CommandSource::Cli, CommandSource::Palette, CommandSource::Unreal, CommandSource::Internal}) {
            CAPTURE(smatchet::cmd::CommandSourceString(source));
            CHECK(reachedHandler(dispatch(source, false, true, false)));
        }
    }
}

TEST_CASE("builtins — only the debug Lua commands evaluate Lua from their arguments") {
    BuiltinsFixture fx;
    std::vector<std::string> names;
    for (const Command& c : fx.Reg.All()) {
        const bool takesCode = std::any_of(c.Params.begin(), c.Params.end(),
                                           [](const ParamSpec& p) { return p.Name == "code" || p.Name == "lua"; });
        CAPTURE(c.Name);
        CHECK(c.EvaluatesLua == takesCode); // a new command that takes code must set the flag too
        if (c.EvaluatesLua) {
            names.push_back(c.Name);
        }
    }
    std::sort(names.begin(), names.end());
    CHECK(names == std::vector<std::string>{"debug.lua_eval", "debug.lua_log_test"});
}

// #3100: the answer of debug.window.screenshot is the outcome of the capture, not of the request.
TEST_CASE("builtins — debug.window.screenshot waits for the file and reports a capture that failed") {
    smatchet_tests::TestEnvGuard env;
    BuiltinsFixture fx;
    std::atomic<bool> done{false};
    CommandResult result = CommandResult::Failure(ErrorCode::HandlerError, "not run");
    std::thread worker([&] {
        result = fx.Reg.Dispatch("debug.window.screenshot", {{"path", "new-folder/shot.png"}}, fx.Ctx);
        done.store(true);
    });
    // This thread is the main loop: it drains, then takes the requested capture as the end of a frame does.
    std::string captured;
    const auto frame = [&](const char* error) {
        fx.App.mainThreadDispatcher.Drain();
        if (g_ui.requestScreenshot) {
            CHECK_FALSE(done.load()); // the file does not exist yet, so the command has not answered
            captured = g_ui.requestScreenshotPath;
            g_ui.requestScreenshot = false;
            smatchet::ui::FinishScreenshotRequest(g_ui, captured, error);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    const char* error = "";
    SUBCASE("written") {}
    SUBCASE("not written") { error = "The PNG file could not be written."; }
    for (int i = 0; i < 9000 && !done.load(); ++i) {
        frame(error);
    }
    if (!done.load()) {
        fx.App.mainThreadDispatcher.BeginShutdown();
        fx.App.mainThreadDispatcher.Drain();
    }
    worker.join();
    REQUIRE_FALSE(captured.empty());
    const std::string folder = captured.substr(0, captured.find_last_of("/\\"));
    CHECK(ghc::filesystem::is_directory(folder)); // the capture itself creates no folders
    if (*error == '\0') {
        REQUIRE(result.Ok);
        CHECK((*result.Data)["path"] == captured);
    } else {
        REQUIRE_FALSE(result.Ok);
        CHECK(result.Error.Message == error);
    }
}

TEST_CASE("builtins — debug.window.screenshot on the UI thread answers pending and refuses a second one") {
    smatchet_tests::TestEnvGuard env;
    BuiltinsFixture fx;
    fx.App.Ui = std::this_thread::get_id();
    const CommandResult first = fx.Reg.Dispatch("debug.window.screenshot", {{"path", "a.png"}}, fx.Ctx);
    REQUIRE(first.Ok);
    CHECK((*first.Data)["pending"] == true);
    const CommandResult second = fx.Reg.Dispatch("debug.window.screenshot", {{"path", "b.png"}}, fx.Ctx);
    CHECK_FALSE(second.Ok); // it would have replaced the first one's file
    CHECK(g_ui.requestScreenshotPath.find("a.png") != std::string::npos);
    g_ui.requestScreenshot = false;

    fx.App.SetNoFrameLoop(true); // a one-shot command: no frame will ever be captured
    CHECK_FALSE(fx.Reg.Dispatch("debug.window.screenshot", {{"path", "c.png"}}, fx.Ctx).Ok);
    CHECK_FALSE(g_ui.requestScreenshot);
}

// #3096: on the UI thread the frame's own settings save persists the flag, so the command must not write the file
// there.
TEST_CASE("builtins — perf.toggle_panel writes the settings file only off the UI thread") {
    smatchet_tests::TestEnvGuard env;
    BuiltinsFixture fx;
    fx.App.Ui = std::this_thread::get_id();
    const bool openBefore = g_ui.showPerformance;
    const auto stored = []() { return ConfigManager::Load().ShowPerformanceWindow; };
    REQUIRE_FALSE(stored());
    const bool initializedBefore = g_ui.cfgInitialized;

    g_ui.cfgInitialized = false; // no frame yet: the first one reads the flag from the file
    REQUIRE(fx.Reg.Dispatch("perf.toggle_panel", {{"open", true}}, fx.Ctx).Ok);
    CHECK(stored());
    REQUIRE(fx.Reg.Dispatch("perf.toggle_panel", {{"open", false}}, fx.Ctx).Ok);
    REQUIRE_FALSE(stored());

    g_ui.cfgInitialized = true;
    const CommandResult onUi = fx.Reg.Dispatch("perf.toggle_panel", {{"open", true}}, fx.Ctx);
    REQUIRE(onUi.Ok);
    CHECK(g_ui.showPerformance);
    CHECK_FALSE(stored());

    const CommandResult offUi = DispatchFromWorker(fx, "perf.toggle_panel", {{"open", true}}, fx.Ctx);
    REQUIRE(offUi.Ok);
    CHECK(stored());
    g_ui.showPerformance = openBefore;
    g_ui.cfgInitialized = initializedBefore;
}

TEST_CASE("scenarios: which callers may start the built-in scenarios") {
    BuiltinsFixture fx;
    smatchet::cmd::RegisterAllScenarios(fx.App.Scenarios());
    const std::vector<std::string> names = fx.App.Scenarios().ListNames();
    REQUIRE(names.size() >= 20U);
    // A dry run answers before anything starts, so this asks only who may start each one.
    const auto mayStart = [&fx](const std::string& name, CommandSource source, bool fromLocalCommandLine) {
        CommandContext ctx = fx.Ctx;
        ctx.Source = source;
        ctx.FromLocalCommandLine = fromLocalCommandLine;
        ctx.DryRun = true;
        const CommandResult r = fx.App.Scenarios().Start(name, nlohmann::json::object(), ctx);
        if (!r.Ok) {
            CHECK(r.Error.Code == ErrorCode::Forbidden);
        }
        return r.Ok;
    };
    std::vector<std::string> openToRemoteCallers;
    for (const std::string& name : names) {
        CAPTURE(name);
        CHECK(mayStart(name, CommandSource::Cli, false));
        CHECK(mayStart(name, CommandSource::Mcp, true)); // the instance the user's own command line started
        const bool mcp = mayStart(name, CommandSource::Mcp, false);
        CHECK(mayStart(name, CommandSource::Lua, false) == mcp);
        if (mcp) {
            openToRemoteCallers.push_back(name);
        }
    }
    // The scenarios an MCP client or a script may start. One that opts out of IScenario::LocalUserOnly is added
    // here by hand, with the review that needs.
    const std::vector<std::string> expected = {};
    CHECK(openToRemoteCallers == expected);
}

TEST_CASE("scenarios: the commands that start or cancel one refuse an MCP client and a script") {
    smatchet_tests::TestEnvGuard env;
    BuiltinsFixture fx;
    smatchet::cmd::RegisterAllScenarios(fx.App.Scenarios());
    const auto dispatch = [&fx](const std::string& command, const nlohmann::json& args, CommandSource source,
                                bool fromLocalCommandLine) {
        CommandContext ctx = fx.Ctx;
        ctx.Source = source;
        ctx.FromLocalCommandLine = fromLocalCommandLine;
        ctx.ConfirmedDestructive = true;
        ctx.DryRun = true;
        return DispatchFromWorker(fx, command, args, ctx);
    };
    const nlohmann::json idle = {{"name", "idle"}};
    for (const CommandSource remote : {CommandSource::Mcp, CommandSource::Lua}) {
        for (const char* command : {"scenario.run", "ui_test.run"}) {
            CAPTURE(command);
            const CommandResult refused = dispatch(command, idle, remote, false);
            REQUIRE_FALSE(refused.Ok);
            CHECK(refused.Error.Code == ErrorCode::Forbidden);
        }
    }
    CHECK(dispatch("scenario.run", idle, CommandSource::Mcp, true).Ok); // the user's own command line
    CHECK(dispatch("scenario.run", idle, CommandSource::Cli, false).Ok);

    // Nothing runs: anyone may ask to cancel.
    CommandContext remote = fx.Ctx;
    remote.Source = CommandSource::Mcp;
    CHECK(DispatchFromWorker(fx, "scenario.cancel", nlohmann::json::object(), remote).Ok);

    // The local user's run: a remote caller cannot end it, they can.
    CommandContext local = fx.Ctx;
    local.Source = CommandSource::Cli;
    local.ConfirmedDestructive = true;
    REQUIRE(DispatchFromWorker(fx, "scenario.run", nlohmann::json{{"name", "idle"}, {"frames", 100000}}, local).Ok);
    REQUIRE(fx.App.Scenarios().Active());
    for (const CommandSource source : {CommandSource::Mcp, CommandSource::Lua}) {
        remote.Source = source;
        const CommandResult refused = DispatchFromWorker(fx, "scenario.cancel", nlohmann::json::object(), remote);
        REQUIRE_FALSE(refused.Ok);
        CHECK(refused.Error.Code == ErrorCode::Forbidden);
        CHECK(fx.App.Scenarios().Active());
    }
    const CommandResult cancelled = DispatchFromWorker(fx, "scenario.cancel", nlohmann::json::object(), local);
    REQUIRE(cancelled.Ok);
    CHECK_FALSE(fx.App.Scenarios().Active());

    // The user's own command line reaches the instance it started over MCP, and may cancel too.
    REQUIRE(DispatchFromWorker(fx, "scenario.run", nlohmann::json{{"name", "idle"}, {"frames", 100000}}, local).Ok);
    remote.Source = CommandSource::Mcp;
    remote.FromLocalCommandLine = true;
    CHECK(DispatchFromWorker(fx, "scenario.cancel", nlohmann::json::object(), remote).Ok);
    CHECK_FALSE(fx.App.Scenarios().Active());
}
