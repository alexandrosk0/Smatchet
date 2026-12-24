#ifndef SMATCHET_LUA_ISSUE_CREATE_SPEC_H
#define SMATCHET_LUA_ISSUE_CREATE_SPEC_H

// Reads the table a script passes to `create_issue` (docs/guides/lua.md) into an IssueDraft. Header-only and free of
// ImGui, so tests/Lua covers it without the binding TU.

#if defined(SMATCHET_WITH_LUA_AUTOMATION)

// <limits> + <cstdint> before sol/sol.hpp: see LuaHookGuard.h.
#include <limits>
#include <cstdint>

#include <sol/sol.hpp>

#include "IssueTableSerializer.h"
#include "Json/LuaJsonConvert.h"
#include "StringUtil.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <exception>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace lua {

/// What one `create_issue` table asks for, in script terms.
struct IssueCreateSpec {
    std::vector<std::pair<std::string, std::string>> Fields; // the script's key, and its value as text
    std::string Error;                                       // not empty: refuse the call, nothing was sent
};

namespace issue_spec_detail {

constexpr int kMaxValueDepth = 64;
constexpr std::size_t kMaxDumpBytes = 4096;
constexpr std::size_t kMaxListLength = 100000;

inline std::string NumberText(double d) {
    // Both bounds are exact doubles; the upper one is 2^63, which an int64_t cannot hold.
    if (d == std::floor(d) && d >= -9223372036854775808.0 && d < 9223372036854775808.0) {
        return std::to_string(static_cast<std::int64_t>(d));
    }
    return std::to_string(d);
}

/// The length of a table that is a plain list (keys 1..n, none missing), else 0.
inline std::size_t ListLength(const sol::table& tbl) {
    std::size_t count = 0;
    std::size_t maxIndex = 0;
    bool onlyIndexes = true;
    tbl.for_each([&](const sol::object& k, const sol::object& /*v*/) {
        if (!onlyIndexes || k.get_type() != sol::type::number || !k.is<std::size_t>()) {
            onlyIndexes = false;
            return;
        }
        const std::size_t index = k.as<std::size_t>();
        if (index == 0) {
            onlyIndexes = false;
            return;
        }
        ++count;
        maxIndex = (std::max)(maxIndex, index);
    });
    return onlyIndexes && count == maxIndex && count <= kMaxListLength ? count : 0;
}

/// Appends `v` to `out` the way JSON import flattens a cell: scalars as text, a list joined with commas, any other
/// table as JSON. `nodes` is the budget of the whole spec: a table can refer to itself, so depth alone does not bound
/// the work. False when the value is nested too deeply or the budget is used up.
inline bool AppendValueText(const sol::object& v, std::size_t maxDump, int depth, std::size_t& nodes,
                            std::string& out) {
    if (depth > kMaxValueDepth || nodes == 0) {
        return false;
    }
    switch (v.get_type()) {
    case sol::type::boolean:
        --nodes;
        out += v.as<bool>() ? "true" : "false";
        return true;
    case sol::type::number:
        --nodes;
        out += NumberText(v.as<double>());
        return true;
    case sol::type::string: {
        const std::string text = v.as<std::string>();
        if (!lua_json_detail::SpendText(nodes, text.size())) {
            return false;
        }
        out += text;
        return true;
    }
    case sol::type::table:
        break;
    default:
        --nodes;
        return true; // nil, functions and userdata have no text
    }

    if (lua_checkstack(v.lua_state(), lua_json_detail::kLuaStackSlotsPerLevel) == 0) {
        return false;
    }
    const sol::table tbl = v.as<sol::table>();
    const std::size_t length = ListLength(tbl);
    if (length > 0) {
        --nodes;
        for (std::size_t i = 1; i <= length; ++i) {
            if (i > 1) {
                out.push_back(',');
            }
            const sol::object item = tbl.raw_get<sol::object>(i);
            if (!AppendValueText(item, maxDump / (length + 1), depth + 1, nodes, out)) {
                return false;
            }
        }
        return true;
    }
    const nlohmann::json asJson = lua_json_detail::LuaToJsonImpl(v, depth, nodes);
    if (nodes == 0) {
        return false;
    }
    try {
        const std::string dumped = asJson.dump();
        out.append(dumped, 0, maxDump);
        if (dumped.size() > maxDump) {
            out += "...";
        }
    } catch (const std::exception&) { // dump() refuses text that is not UTF-8
        out.push_back('?');
    }
    return true;
}

/// Reads one level of the spec. `nested` receives the `fields` table when this level may have one.
inline void ReadLevel(const sol::table& level, std::size_t& nodes, sol::object* nested, IssueCreateSpec& out) {
    level.for_each([&](const sol::object& k, const sol::object& v) {
        if (!out.Error.empty() || k.get_type() != sol::type::string) {
            return;
        }
        std::string key = k.as<std::string>();
        const std::string low = ToLowerAsciiCopy(key);
        if (low == "offline" || low == "queue_offline") {
            return;
        }
        if (low == "fields" && v.get_type() == sol::type::table) {
            if (nested == nullptr) {
                out.Error = "create_issue: 'fields' cannot contain another 'fields' table";
                return;
            }
            *nested = v;
            return;
        }
        std::string text;
        if (!AppendValueText(v, kMaxDumpBytes, 0, nodes, text)) {
            out.Error = "create_issue: the value of '" + key.substr(0, 64) +
                        "' is too large, nested too deeply or refers to itself";
            return;
        }
        out.Fields.emplace_back(std::move(key), std::move(text));
    });
}

/// The draft key or tracker field id a script's key stands for: what CSV import accepts, plus the names lua.md lists.
inline std::string ResolveSpecKey(const std::string& rawKey, const std::vector<TrackerField>& catalog) {
    const std::string low = ToLowerAsciiCopy(rawKey);
    if (low == "projectkey" || low == "project_key") {
        return "project";
    }
    if (low == "parentkey" || low == "parent_key") {
        return "parent";
    }
    if (low == "existingissuekey" || low == "existing_issue_key") {
        return IssueTableSerializer::ResolveColumnKey("key", catalog);
    }
    if (low == "issuetypename" || low == "issue_type_name") {
        return "issuetype";
    }
    return IssueTableSerializer::ResolveColumnKey(rawKey, catalog);
}

} // namespace issue_spec_detail

/// Reads `spec` and its optional `fields` table. Never throws for what a script put in the table: `Error` says why it
/// was refused.
inline IssueCreateSpec ReadIssueCreateSpec(const sol::table& spec) {
    IssueCreateSpec out;
    std::size_t nodes = lua_json_detail::kJsonToLuaMaxNodes;
    sol::object nested;
    issue_spec_detail::ReadLevel(spec, nodes, &nested, out);
    if (out.Error.empty() && nested.valid() && nested.get_type() == sol::type::table) {
        issue_spec_detail::ReadLevel(nested.as<sol::table>(), nodes, nullptr, out);
    }
    return out;
}

/// Writes the spec's fields over `draft`. The issue type goes last: a type name replaces the id the draft had, a type
/// id replaces the name, and with both the id wins, whatever order the script's table had.
inline void ApplyIssueCreateSpec(const IssueCreateSpec& spec, const std::vector<TrackerField>& catalog,
                                 IssueDraft& draft) {
    const std::string* typeName = nullptr;
    const std::string* typeId = nullptr;
    for (const auto& field : spec.Fields) {
        const std::string low = ToLowerAsciiCopy(field.first);
        if (low == "issuetypeid" || low == "issue_type_id") {
            typeId = &field.second;
            continue;
        }
        const std::string key = issue_spec_detail::ResolveSpecKey(field.first, catalog);
        if (key == "issuetype") {
            typeName = &field.second;
        } else {
            IssueTableSerializer::ApplyKeyValueToDraft(draft, key, field.second);
        }
    }
    if (typeName != nullptr) {
        IssueTableSerializer::ApplyKeyValueToDraft(draft, "issuetype", *typeName);
    }
    const std::string id = typeId != nullptr ? TrimCopy(*typeId) : std::string();
    if (!id.empty()) {
        if (typeName == nullptr) {
            draft.IssueTypeName.clear();
        }
        draft.IssueTypeId = id;
    }
}

/// The draft `spec` asks for. An update of an existing issue holds only the fields the script named; a new issue
/// starts from `seed` (the last grid row and Settings). False with `outError` set when the spec is refused.
template <typename SeedFn>
bool BuildDraftFromIssueCreateSpec(const IssueCreateSpec& spec, const std::vector<TrackerField>& catalog, SeedFn&& seed,
                                   IssueDraft& outDraft, std::string& outError) {
    if (!spec.Error.empty()) {
        outError = spec.Error;
        return false;
    }
    IssueDraft named;
    ApplyIssueCreateSpec(spec, catalog, named);
    if (!named.StagedAttachments.empty()) {
        // A script has no file access: a path it names would be read and sent to the tracker.
        outError = "create_issue: a script cannot attach files; add attachments in the app";
        return false;
    }
    if (!named.ExistingIssueKey.empty()) {
        outDraft = std::move(named);
        return true;
    }
    outDraft = seed();
    ApplyIssueCreateSpec(spec, catalog, outDraft);
    return true;
}

} // namespace lua
} // namespace smatchet

#endif // SMATCHET_WITH_LUA_AUTOMATION

#endif // SMATCHET_LUA_ISSUE_CREATE_SPEC_H
