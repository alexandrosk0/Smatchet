// CommandRegistry::Dispatch coerces each declared argument to its ParamType before the handler
// runs. An Int param arriving as a JSON float outside long long's range (1e77 from an MCP, CLI
// or Lua caller) must be rejected, never cast: that cast is undefined behaviour.

#include "../support/TestEnvGuard.h"

#include <doctest/doctest.h>

#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "ConfigManager.h"

#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <fstream>
#include <limits>
#include <memory>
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

namespace fs = ghc::filesystem;

constexpr std::uintmax_t kOverReadCap = 64u * 1024u * 1024u + 1u; // unreadable on every platform, also as root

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

TEST_CASE("CommandRegistry: an Int argument keeps the largest and smallest signed 64-bit values") {
    CommandRegistry reg;
    RegisterIntEcho(reg);
    const nlohmann::json good[] = {nlohmann::json((std::numeric_limits<long long>::min)()),
                                   nlohmann::json((std::numeric_limits<long long>::max)()),
                                   nlohmann::json(9223372036854775807ULL)};
    for (const nlohmann::json& v : good) {
        CAPTURE(v.dump());
        const CommandResult r = reg.Dispatch("test.int_echo", {{"n", v}}, CliCtx());
        REQUIRE(r.Ok);
        REQUIRE(r.Data != nullptr);
        CHECK((*r.Data)["n"] == v);
    }
}

// Pins today's behaviour, which is wrong: read as signed, 2^64 - 1 is -1 and passes the declared maximum.
TEST_CASE("CommandRegistry: an Int argument above the signed 64-bit range reaches the handler") {
    CommandRegistry reg;
    RegisterIntEcho(reg);
    Command bounded;
    bounded.Name = "test.bounded";
    ParamSpec n;
    n.Name = "n";
    n.Type = ParamType::Int;
    n.MinInt = std::make_shared<long long>(-5);
    n.MaxInt = std::make_shared<long long>(10);
    bounded.Params = {n};
    bounded.Handler = [](const nlohmann::json&, const CommandContext&) {
        return CommandResult::Success(nlohmann::json::object());
    };
    reg.Register(bounded);
    const nlohmann::json bad[] = {nlohmann::json(9223372036854775808ULL),
                                  nlohmann::json((std::numeric_limits<unsigned long long>::max)())};
    for (const nlohmann::json& v : bad) {
        CAPTURE(v.dump());
        for (const char* name : {"test.int_echo", "test.bounded"}) {
            const CommandResult r = reg.Dispatch(name, {{"n", v}}, CliCtx());
            CHECK(r.Ok ==
                  (std::string(name) == "test.int_echo" || v.get<unsigned long long>() > 9223372036854775808ULL));
        }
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

// The saved names are unknown in such a session, so its first palette command must not replace them (#2646).
TEST_CASE("CommandRegistry: recents saved in a config that could not be read at load are not replaced") {
    smatchet_tests::TestEnvGuard env;
    const std::string path = ConfigManager::GetConfigPath();
    {
        CommandRegistry reg;
        reg.RecordRecent("saved.one");
        reg.SaveRecents();
    }
    const std::uintmax_t savedSize = fs::file_size(path);
    std::vector<std::string> expected{"saved.one"};
    SUBCASE("readable: the new command is added") { expected = {"new.one", "saved.one"}; }
    SUBCASE("unreadable: the saved ones stay as they are") { fs::resize_file(path, kOverReadCap); }
    CommandRegistry session;
    session.LoadRecents();

    fs::resize_file(path, savedSize); // readable again: only the session's own rule protects the file now
    ConfigManager::InvalidateCache();
    session.RecordRecent("new.one");
    session.SaveRecents();
    CHECK(session.Recents(1) == std::vector<std::string>{"new.one"});

    CommandRegistry next;
    next.LoadRecents();
    CHECK(next.Recents(8) == expected);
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
