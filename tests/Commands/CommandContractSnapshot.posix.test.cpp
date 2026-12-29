// Frozen contract surfaces (release gate R6): the command registry and the MCP tool list built from it.
// Both snapshots are generated from a real registry: every builtin, view and pane command registered on a headless
// AppController, read back through CommandRegistry::All(), so a command added tomorrow is in the surface without
// anyone listing it. Summaries and descriptions are prose and are not frozen; names, argument types, required
// flags, defaults, enums, bounds, aliases and behaviour flags are. Linked into SmatchetCommandsTests, which builds
// with MCP, AI, Whisper and Lua off: what the full application adds is in the `*-app.snap` files
// (tests/ui/contract_app_profile.test.cpp).

#include <doctest/doctest.h>

#include "../support/CommandContractEntries.h"
#include "../support/ContractSnapshotDoctest.h"
#include "../support/TestEnvGuard.h"

#include "AppController.h"
#include "Commands/BuiltinCommands.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/PaneCommands.h"
#include "Commands/ViewCommands.h"
#include "SmatchetUiSession.h"
#include "Views.h"

#include <cstddef>
#include <string>
#include <vector>

using smatchet::cmd::Command;
using smatchet::cmd::ParamSpec;
using smatchet_tests::contract::AddedCommandEntryBreaks;
using smatchet_tests::contract::AddedToolEntryBreaks;
using smatchet_tests::contract::ArgumentValue;
using smatchet_tests::contract::CheckAgainstCheckedInSnapshot;
using smatchet_tests::contract::CommandEntries;
using smatchet_tests::contract::Entries;
using smatchet_tests::contract::McpToolEntries;
using smatchet_tests::contract::Surface;

namespace {

const char* const kProfile = "SmatchetCommandsTests on the posix-core-check preset (MCP, AI, Whisper and Lua off); "
                             "builtin + view.* + pane.* commands";

// Every command the app registers at startup, on a controller that is never initialized: registration only
// stores the handlers, none runs here.
struct FullRegistryFixture {
    smatchet_tests::TestEnvGuard Env;
    AppController App;
    Views ViewState;

    FullRegistryFixture() {
        smatchet::cmd::RegisterBuiltinCommands(App.Commands(), App);
        smatchet::cmd::RegisterViewCommands(App, ViewState);
        smatchet::cmd::RegisterPaneCommands(App, App, g_ui);
    }

    std::vector<Command> All() { return App.Commands().All(); }
};

std::size_t CountWithPrefix(const Entries& entries, const std::string& prefix) {
    std::size_t count = 0;
    for (const auto& entry : entries) {
        if (entry.first.compare(0, prefix.size(), prefix) == 0) {
            ++count;
        }
    }
    return count;
}

} // namespace

TEST_CASE("contract snapshot: command names, aliases, flags and argument schemas") {
    FullRegistryFixture fx;
    const Entries entries = CommandEntries(fx.All());

    // The three registration paths each contributed: a registry holding only one of them is not the surface.
    CHECK(entries.count("command commands.list") == 1);
    CHECK(entries.count("command view.list") == 1);
    CHECK(entries.count("command pane.list") == 1);
    CHECK(CountWithPrefix(entries, "command ") >= 120);
    CHECK(CountWithPrefix(entries, "argument ") >= 100);

    Surface surface;
    surface.Name = "commands";
    surface.FileName = "commands.snap";
    surface.Profile = kProfile;
    surface.MinEntries = 280;
    surface.AddedIsBreaking = AddedCommandEntryBreaks;
    CheckAgainstCheckedInSnapshot(surface, entries);
}

TEST_CASE("contract snapshot: a new required argument on an existing command is a breaking addition") {
    Entries snapshot;
    snapshot["command ticket.get"] = "category=ticket flags=[]";
    CHECK(AddedCommandEntryBreaks("argument ticket.get key", "type=string required=yes", snapshot));
    CHECK_FALSE(AddedCommandEntryBreaks("argument ticket.get fields", "type=string required=no", snapshot));
    // A required argument of a command that is itself new breaks nobody.
    CHECK_FALSE(AddedCommandEntryBreaks("argument ticket.new key", "type=string required=yes", snapshot));
    CHECK_FALSE(AddedCommandEntryBreaks("command ticket.new", "category=ticket flags=[]", snapshot));
    // A new allowed value widens what a caller may pass.
    CHECK_FALSE(AddedCommandEntryBreaks("enum ticket.get format json", "allowed", snapshot));

    // A command that takes over a name callers reached through an alias changes what that name runs.
    snapshot["alias notifications"] = "view.toggle.notifications";
    CHECK(AddedCommandEntryBreaks("command notifications", "category=view flags=[]", snapshot));

    Entries tools;
    tools["tool ticket.get"] = "visible-to=every-client inputSchema={\"type\":\"object\"}";
    CHECK(AddedToolEntryBreaks("tool-argument ticket.get key", "required=yes schema={\"type\":\"string\"}", tools));
    CHECK_FALSE(
        AddedToolEntryBreaks("tool-argument ticket.get fields", "required=no schema={\"type\":\"string\"}", tools));
    CHECK_FALSE(AddedToolEntryBreaks("tool-argument ticket.new key", "required=yes schema={}", tools));
    CHECK_FALSE(AddedToolEntryBreaks("tool-enum ticket.get format json", "allowed", tools));
}

TEST_CASE("contract snapshot: an app-only addition is judged against the light build's entries too") {
    using smatchet_tests::contract::JudgedWithBase;
    Entries light;
    light["command debug.log"] = "category=debug flags=[]";
    light["alias notifications"] = "view.toggle.notifications";
    light["tool debug.log"] = "visible-to=every-client inputSchema={\"type\":\"object\"}";
    const Entries app; // the app's own file knows none of them
    const auto commandBreaks = JudgedWithBase(light, AddedCommandEntryBreaks);
    const auto toolBreaks = JudgedWithBase(light, AddedToolEntryBreaks);

    CHECK(commandBreaks("argument debug.log message", "type=string required=yes", app));
    CHECK(commandBreaks("command notifications", "category=view flags=[]", app));
    CHECK(toolBreaks("tool-argument debug.log message", "required=yes schema={}", app));
    CHECK_FALSE(commandBreaks("argument debug.log level", "type=string required=no", app));
    CHECK_FALSE(commandBreaks("argument ai.new prompt", "type=string required=yes", app));
}

TEST_CASE("contract snapshot: restricting an argument to an enum changes the argument's entry") {
    ParamSpec open;
    open.Name = "mode";
    ParamSpec restricted = open;
    restricted.Enum = {"a", "b"};
    CHECK(ArgumentValue(open) != ArgumentValue(restricted));
    CHECK(ArgumentValue(restricted).find("enum=restricted") != std::string::npos);
}

TEST_CASE("contract snapshot: MCP tool names, visibility and input schemas") {
    FullRegistryFixture fx;
    const std::vector<Command> commands = fx.All();
    const Entries entries = McpToolEntries(commands);

    // Every registered command is published to some caller, plus run_lua.
    CHECK(CountWithPrefix(entries, "tool ") == commands.size() + 1);
    CHECK(CountWithPrefix(entries, "tool-argument ") >= 100);
    CHECK(entries.count("tool run_lua") == 1);
    CHECK(entries.count("tool commands.list") == 1);

    Surface surface;
    surface.Name = "mcp-tools";
    surface.FileName = "mcp-tools.snap";
    surface.Profile =
        kProfile + std::string("; tools/list entries from mcp::pure::AppendRegistryToolEntries + run_lua");
    surface.MinEntries = 250;
    surface.AddedIsBreaking = AddedToolEntryBreaks;
    CheckAgainstCheckedInSnapshot(surface, entries);
}
