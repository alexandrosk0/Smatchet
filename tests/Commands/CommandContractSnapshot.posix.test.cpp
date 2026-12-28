// Frozen contract surfaces (release gate R6): the command registry and the MCP tool list built from it.
// Both snapshots are generated from a real registry: every builtin, view and pane command registered on a headless
// AppController, read back through CommandRegistry::All(), so a command added tomorrow is in the surface without
// anyone listing it. Summaries and descriptions are prose and are not frozen; names, argument types, required
// flags, defaults, enums, bounds, aliases and behaviour flags are. Linked into SmatchetCommandsTests, which builds
// with MCP, AI, Whisper and Lua off: commands that exist only with those on are not in these files
// (tests/contracts/README.md § What is not covered).

#include <doctest/doctest.h>

#include "../support/ContractSnapshotDoctest.h"
#include "../support/TestEnvGuard.h"

#include "AppController.h"
#include "Commands/BuiltinCommands.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/PaneCommands.h"
#include "Commands/ViewCommands.h"
#include "McpJsonRpcPure.h"
#include "SmatchetUiSession.h"
#include "Views.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <set>
#include <string>
#include <vector>

using smatchet::cmd::Command;
using smatchet::cmd::ParamSpec;
using smatchet::cmd::ParamType;
using smatchet_tests::contract::CheckAgainstCheckedInSnapshot;
using smatchet_tests::contract::Entries;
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

const char* ParamTypeName(ParamType type) {
    switch (type) {
    case ParamType::String:
        return "string";
    case ParamType::Int:
        return "int";
    case ParamType::Bool:
        return "bool";
    case ParamType::Number:
        return "number";
    case ParamType::Json:
        return "json";
    }
    return "unknown";
}

std::string JoinNames(const std::vector<std::string>& names) {
    std::string joined;
    for (const std::string& name : names) {
        if (!joined.empty()) {
            joined += ",";
        }
        joined += name;
    }
    return joined;
}

std::string CommandFlags(const Command& command) {
    std::vector<std::string> flags;
    const auto add = [&flags](bool on, const char* name) {
        if (on) {
            flags.push_back(name);
        }
    };
    add(command.Destructive, "destructive");
    add(command.Idempotent, "idempotent");
    add(command.AsyncSafe, "asyncSafe");
    add(command.DryRunSupported, "dryRun");
    add(command.LocalUserOnly, "localUserOnly");
    add(command.DeveloperOnly, "developerOnly");
    add(command.EvaluatesLua, "evaluatesLua");
    return JoinNames(flags);
}

std::string ArgumentValue(const ParamSpec& param) {
    std::string value =
        std::string("type=") + ParamTypeName(param.Type) + " required=" + (param.Required ? "yes" : "no");
    if (param.Default && !param.Default->is_null()) {
        value += " default=" + param.Default->dump();
    }
    if (param.MinInt) {
        value += " min=" + std::to_string(*param.MinInt);
    }
    if (param.MaxInt) {
        value += " max=" + std::to_string(*param.MaxInt);
    }
    if (param.MaxLen != 0) {
        value += " maxLen=" + std::to_string(param.MaxLen);
    }
    // The registry rejects a value outside a non-empty enum, so restricting a free-form argument shows here as
    // a changed entry. The allowed values are entries of their own.
    if (!param.Enum.empty()) {
        value += " enum=restricted";
    }
    return value;
}

// One entry per command, alias, argument and enum value, so a diff names exactly what moved.
Entries CommandEntries(const std::vector<Command>& commands) {
    Entries entries;
    for (const Command& command : commands) {
        entries["command " + command.Name] = "category=" + command.Category + " flags=[" + CommandFlags(command) + "]";
        for (const std::string& alias : command.Aliases) {
            // The registry keeps the first command that claims an alias. Two claims are written as such, so a
            // second claim on an existing alias changes its entry whichever of the two the registry runs.
            std::string& target = entries["alias " + alias];
            target = target.empty() ? command.Name : "claimed-twice: " + target + ", " + command.Name;
        }
        for (const ParamSpec& param : command.Params) {
            entries["argument " + command.Name + " " + param.Name] = ArgumentValue(param);
            // One entry per allowed value: a value added to an enum is additive, a value taken away is not.
            for (const std::string& allowed : param.Enum) {
                entries["enum " + command.Name + " " + param.Name + " " + allowed] = "allowed";
            }
        }
    }
    return entries;
}

// True when `id` is `<argumentPrefix><owner> <argument>`, the argument is required, and `<ownerPrefix><owner>` was
// already in the snapshot: a new argument a caller must now pass breaks every existing call.
bool AddsRequiredArgumentToExisting(const std::string& id, const std::string& value, const Entries& snapshot,
                                    const std::string& argumentPrefix, const std::string& ownerPrefix) {
    if (id.compare(0, argumentPrefix.size(), argumentPrefix) != 0 || value.find("required=yes") == std::string::npos) {
        return false;
    }
    const std::size_t nameEnd = id.find(' ', argumentPrefix.size());
    if (nameEnd == std::string::npos) {
        return false;
    }
    return snapshot.count(ownerPrefix + id.substr(argumentPrefix.size(), nameEnd - argumentPrefix.size())) != 0;
}

// Additions to the command list that break a caller: a new required argument on an existing command, and a new
// command whose name was an alias, because an exact name wins over an alias and the old target is no longer run.
bool AddedCommandEntryBreaks(const std::string& id, const std::string& value, const Entries& snapshot) {
    const std::string commandPrefix = "command ";
    if (id.compare(0, commandPrefix.size(), commandPrefix) == 0) {
        return snapshot.count("alias " + id.substr(commandPrefix.size())) != 0;
    }
    return AddsRequiredArgumentToExisting(id, value, snapshot, "argument ", commandPrefix);
}

bool AddedToolEntryBreaks(const std::string& id, const std::string& value, const Entries& snapshot) {
    return AddsRequiredArgumentToExisting(id, value, snapshot, "tool-argument ", "tool ");
}

std::set<std::string> ToolNames(const std::vector<Command>& commands, bool localCommandLine, bool luaAllowed) {
    nlohmann::json tools = nlohmann::json::array();
    smatchet::mcp::pure::AppendRegistryToolEntries(commands, localCommandLine, luaAllowed, tools);
    std::set<std::string> names;
    for (const nlohmann::json& tool : tools) {
        names.insert(tool.value("name", std::string()));
    }
    return names;
}

std::string VisibleTo(const std::string& name, const std::set<std::string>& always,
                      const std::set<std::string>& withCommandLine, const std::set<std::string>& withLua) {
    if (always.count(name) != 0) {
        return "every-client";
    }
    if (withCommandLine.count(name) != 0) {
        return "command-line-instance";
    }
    if (withLua.count(name) != 0 || name == "run_lua") {
        return "lua-allowed";
    }
    return "command-line-instance+lua-allowed";
}

bool SchemaRequires(const nlohmann::json& schema, const std::string& property) {
    const nlohmann::json::const_iterator required = schema.find("required");
    if (required == schema.end() || !required->is_array()) {
        return false;
    }
    for (const nlohmann::json& name : *required) {
        if (name.is_string() && name.get<std::string>() == property) {
            return true;
        }
    }
    return false;
}

// One tool of tools/list as entries: the tool, each property of its input schema, and each allowed value, so a
// new optional property or a new allowed value reads as an addition and not as a changed tool. The per-argument
// prose is left out.
void AppendToolEntries(const std::string& name, const std::string& visibleTo, nlohmann::json schema, Entries& out) {
    nlohmann::json properties = nlohmann::json::object();
    const nlohmann::json::iterator found = schema.find("properties");
    if (found != schema.end() && found->is_object()) {
        properties = *found;
    }
    for (nlohmann::json::iterator property = properties.begin(); property != properties.end(); ++property) {
        nlohmann::json shape = property.value();
        std::string value = std::string("required=") + (SchemaRequires(schema, property.key()) ? "yes" : "no");
        if (shape.is_object()) {
            shape.erase("description");
            const nlohmann::json::iterator allowed = shape.find("enum");
            if (allowed != shape.end() && allowed->is_array()) {
                for (const nlohmann::json& one : *allowed) {
                    const std::string text = one.is_string() ? one.get<std::string>() : one.dump();
                    out["tool-enum " + name + " " + property.key() + " " + text] = "allowed";
                }
                shape.erase("enum");
                value += " enum=restricted";
            }
        }
        out["tool-argument " + name + " " + property.key()] = value + " schema=" + shape.dump();
    }
    // What is left says how the object itself is validated (its type, whether unknown properties pass).
    schema.erase("properties");
    schema.erase("required");
    out["tool " + name] = "visible-to=" + visibleTo + " inputSchema=" + schema.dump();
}

// tools/list as the server builds it. Each tool is tagged with the caller that can see it: every MCP client, only
// the command line's own instance, or only a server that allows Lua.
Entries McpToolEntries(const std::vector<Command>& commands) {
    const std::set<std::string> always = ToolNames(commands, false, false);
    const std::set<std::string> withCommandLine = ToolNames(commands, true, false);
    const std::set<std::string> withLua = ToolNames(commands, false, true);

    nlohmann::json everything = nlohmann::json::array();
    smatchet::mcp::pure::AppendRegistryToolEntries(commands, true, true, everything);
    everything.push_back(smatchet::mcp::pure::BuildRunLuaToolEntry());

    Entries entries;
    for (const nlohmann::json& tool : everything) {
        const std::string name = tool.value("name", std::string());
        AppendToolEntries(name, VisibleTo(name, always, withCommandLine, withLua),
                          tool.value("inputSchema", nlohmann::json::object()), entries);
    }
    return entries;
}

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
