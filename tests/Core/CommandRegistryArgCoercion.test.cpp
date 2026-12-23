// CommandRegistry::Dispatch coerces each declared argument to its ParamType before the handler
// runs. An Int param arriving as a JSON float outside long long's range (1e77 from an MCP, CLI
// or Lua caller) must be rejected, never cast: that cast is undefined behaviour.

#include "../support/TestEnvGuard.h"

#include <doctest/doctest.h>

#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "ConfigManager.h"

#include <nlohmann/json.hpp>

#include <fstream>
#include <string>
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

// Registers `test.int_echo`, whose handler echoes its coerced `n` argument.
void RegisterIntEcho(CommandRegistry& reg) {
    Command c;
    c.Name = "test.int_echo";
    ParamSpec n;
    n.Name = "n";
    n.Type = ParamType::Int;
    n.Required = true;
    c.Params = {n};
    c.Handler = [](const nlohmann::json& args, const CommandContext&) {
        return CommandResult::Success(nlohmann::json{{"n", args["n"]}});
    };
    reg.Register(c);
}

CommandContext CliCtx() {
    CommandContext ctx;
    ctx.Source = CommandSource::Cli;
    return ctx;
}

} // namespace

TEST_CASE("CommandRegistry: an Int argument given as an in-range float truncates toward zero") {
    CommandRegistry reg;
    RegisterIntEcho(reg);
    const CommandResult r = reg.Dispatch("test.int_echo", {{"n", 42.9}}, CliCtx());
    REQUIRE(r.Ok);
    REQUIRE(r.Data != nullptr);
    CHECK((*r.Data)["n"] == 42);
}

TEST_CASE("CommandRegistry: an Int argument given as an out-of-range float is a validation error") {
    CommandRegistry reg;
    RegisterIntEcho(reg);
    const nlohmann::json bad[] = {nlohmann::json(1e77), nlohmann::json(-1e77), nlohmann::json(9.3e18)};
    for (const nlohmann::json& v : bad) {
        CAPTURE(v.dump());
        const CommandResult r = reg.Dispatch("test.int_echo", {{"n", v}}, CliCtx());
        CHECK_FALSE(r.Ok);
        CHECK(r.Error.Code == ErrorCode::ValidationError);
    }
}

// A successful run is listed in recents unless the caller says not to (CommandContext::RecordRecent): the
// palette's view switcher runs view.activate with an id and lists itself instead (INPUT_UX_AUDIT.md #65).
TEST_CASE("CommandRegistry: a run with RecordRecent off is not listed in recents") {
    CommandRegistry reg;
    RegisterIntEcho(reg);
    CommandContext quiet = CliCtx();
    quiet.RecordRecent = false;
    REQUIRE(reg.Dispatch("test.int_echo", {{"n", 1}}, quiet).Ok);
    CHECK(reg.Recents(8).empty());
    REQUIRE(reg.Dispatch("test.int_echo", {{"n", 2}}, CliCtx()).Ok);
    const std::vector<std::string> recents = reg.Recents(8);
    REQUIRE(recents.size() == 1U);
    CHECK(recents.front() == "test.int_echo");
}

// The palette saves the recents on the frame thread: they go through the config-save worker, which writes
// synchronously here because it is not running (as in the CLI).
TEST_CASE("CommandRegistry: recents are kept in the config, newest first") {
    smatchet_tests::TestEnvGuard env;
    {
        CommandRegistry reg;
        reg.RecordRecent("a.first");
        reg.RecordRecent("b.second");
        reg.SaveRecents();
    }
    ConfigManager::InvalidateCache();
    CommandRegistry next;
    next.LoadRecents();
    CHECK(next.Recents(8) == std::vector<std::string>{"b.second", "a.first"});
}

TEST_CASE("CommandRegistry: recents of an older version are read from cmd_recents.json until the first save") {
    smatchet_tests::TestEnvGuard env;
    const std::string path = ConfigManager::GetUserDataDirectory() + "cmd_recents.json";
    {
        std::ofstream legacy(path, std::ios::binary);
        legacy << "[\"old.one\", 7, \"old.two\"]";
        REQUIRE(legacy.good());
    }
    CommandRegistry reg;
    reg.LoadRecents();
    CHECK(reg.Recents(8) == std::vector<std::string>{"old.one", "old.two"});

    reg.RecordRecent("new.one");
    reg.SaveRecents();
    ConfigManager::InvalidateCache();
    CommandRegistry next;
    next.LoadRecents();
    CHECK(next.Recents(8) == std::vector<std::string>{"new.one", "old.one", "old.two"});
}

TEST_CASE("CommandRegistry: a damaged cmd_recents.json loads as no recents") {
    smatchet_tests::TestEnvGuard env;
    {
        std::ofstream legacy(ConfigManager::GetUserDataDirectory() + "cmd_recents.json", std::ios::binary);
        legacy << "[\"cut off";
    }
    CommandRegistry reg;
    reg.LoadRecents();
    CHECK(reg.Recents(8).empty());
}
