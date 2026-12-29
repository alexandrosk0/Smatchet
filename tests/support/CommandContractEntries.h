#ifndef SMATCHET_TESTS_COMMAND_CONTRACT_ENTRIES_H
#define SMATCHET_TESTS_COMMAND_CONTRACT_ENTRIES_H

// The entries of the command and MCP tool contract surfaces, read from a registry's commands. Shared by the test of
// the light build (tests/Commands/CommandContractSnapshot.posix.test.cpp) and the test of the full application
// (tests/ui/contract_app_profile.test.cpp), so both write the same lines. Test-framework-free.

#include "ContractSnapshot.h"

#include "Commands/Command.h"
#include "McpJsonRpcPure.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <set>
#include <string>
#include <vector>

namespace smatchet_tests {
namespace contract {

using smatchet::cmd::Command;
using smatchet::cmd::ParamSpec;
using smatchet::cmd::ParamType;

inline const char* ParamTypeName(ParamType type) {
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

inline std::string JoinNames(const std::vector<std::string>& names) {
    std::string joined;
    for (const std::string& name : names) {
        if (!joined.empty()) {
            joined += ",";
        }
        joined += name;
    }
    return joined;
}

inline std::string CommandFlags(const Command& command) {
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

inline std::string ArgumentValue(const ParamSpec& param) {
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
inline Entries CommandEntries(const std::vector<Command>& commands) {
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
inline bool AddsRequiredArgumentToExisting(const std::string& id, const std::string& value, const Entries& snapshot,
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
inline bool AddedCommandEntryBreaks(const std::string& id, const std::string& value, const Entries& snapshot) {
    const std::string commandPrefix = "command ";
    if (id.compare(0, commandPrefix.size(), commandPrefix) == 0) {
        return snapshot.count("alias " + id.substr(commandPrefix.size())) != 0;
    }
    return AddsRequiredArgumentToExisting(id, value, snapshot, "argument ", commandPrefix);
}

inline bool AddedToolEntryBreaks(const std::string& id, const std::string& value, const Entries& snapshot) {
    return AddsRequiredArgumentToExisting(id, value, snapshot, "tool-argument ", "tool ");
}

inline std::set<std::string> ToolNames(const std::vector<Command>& commands, bool localCommandLine, bool luaAllowed) {
    nlohmann::json tools = nlohmann::json::array();
    smatchet::mcp::pure::AppendRegistryToolEntries(commands, localCommandLine, luaAllowed, tools);
    std::set<std::string> names;
    for (const nlohmann::json& tool : tools) {
        names.insert(tool.value("name", std::string()));
    }
    return names;
}

inline std::string VisibleTo(const std::string& name, const std::set<std::string>& always,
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

inline bool SchemaRequires(const nlohmann::json& schema, const std::string& property) {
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
inline void AppendToolEntries(const std::string& name, const std::string& visibleTo, nlohmann::json schema,
                              Entries& out) {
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
inline Entries McpToolEntries(const std::vector<Command>& commands) {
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

} // namespace contract
} // namespace smatchet_tests

#endif // SMATCHET_TESTS_COMMAND_CONTRACT_ENTRIES_H
