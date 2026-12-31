#include "Commands/CommandRegistry.h"

#include "AppActivity.h"

#include "Commands/FuzzyMatch.h"
#include "Commands/ParamBoundsPure.h"
#include "ConfigManager.h"
#include "Persistence/FieldEditAuditSource.h"
#include "ConfigSaveWorker.h"
#include "TunableLimits.h"
#include "Json/BoundedJsonParse.h"
#include "JsonParseUtil.h"
#include "Logger.h"

#include <cstdio>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <exception>
#include <memory>
#include <stdexcept>
#include <utility>

#include <nlohmann/json.hpp>

namespace smatchet {
namespace cmd {

namespace {

// Process-wide, so no two registries ever report the same revision.
std::uint64_t NextRevision() noexcept {
    static std::atomic<std::uint64_t> s_next{1};
    return s_next.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

CommandRegistry::CommandRegistry() : revision_(NextRevision()) {}
CommandRegistry::~CommandRegistry() = default;

void CommandRegistry::Register(Command cmd) {
    if (cmd.Name.empty() || !cmd.Handler) {
        throw std::runtime_error("CommandRegistry::Register requires Name + Handler");
    }
    std::lock_guard<std::mutex> lk(mutex_);
    if (byName_.find(cmd.Name) != byName_.end()) {
        throw std::runtime_error("CommandRegistry: duplicate command name '" + cmd.Name + "'");
    }
    // Aliases — first writer wins; later collisions log + skip rather than throw so
    // that legitimate command registration isn't blocked by a stale alias.
    for (const std::string& a : cmd.Aliases) {
        if (a.empty() || a == cmd.Name)
            continue;
        auto inserted = aliasToName_.emplace(a, cmd.Name);
        if (!inserted.second) {
            LOG_WARN("CommandRegistry: alias '%s' already maps to '%s' (ignoring re-bind from '%s')", a.c_str(),
                     inserted.first->second.c_str(), cmd.Name.c_str());
        }
    }
    byName_.emplace(cmd.Name, std::move(cmd));
    revision_.store(NextRevision(), std::memory_order_release);
}

bool CommandRegistry::HasExact(const std::string& name) const {
    std::lock_guard<std::mutex> lk(mutex_);
    return byName_.find(name) != byName_.end();
}

bool CommandRegistry::Contains(const std::string& name) const {
    std::lock_guard<std::mutex> lk(mutex_);
    return FindHoldingLock(name) != nullptr;
}

const Command* CommandRegistry::FindLocked(const std::string& name) const {
    // The UI thread resolves labels through this while another thread can Register: an unlocked
    // find racing an insert's rehash is a data race. The pointer itself outlives the lock (see the
    // header).
    std::lock_guard<std::mutex> lk(mutex_);
    return FindHoldingLock(name);
}

const Command* CommandRegistry::FindHoldingLock(const std::string& name) const {
    auto it = byName_.find(name);
    if (it != byName_.end())
        return &it->second;
    auto a = aliasToName_.find(name);
    if (a != aliasToName_.end()) {
        auto it2 = byName_.find(a->second);
        if (it2 != byName_.end())
            return &it2->second;
    }
    return nullptr;
}

std::vector<Command> CommandRegistry::All() const {
    std::lock_guard<std::mutex> lk(mutex_);
    std::vector<Command> out;
    out.reserve(byName_.size());
    for (const auto& kv : byName_) {
        out.push_back(kv.second);
    }
    std::sort(out.begin(), out.end(), [](const Command& a, const Command& b) { return a.Name < b.Name; });
    return out;
}

std::vector<Command> CommandRegistry::ByCategory(const std::string& category) const {
    std::lock_guard<std::mutex> lk(mutex_);
    std::vector<Command> out;
    for (const auto& kv : byName_) {
        if (kv.second.Category == category) {
            out.push_back(kv.second);
        }
    }
    std::sort(out.begin(), out.end(), [](const Command& a, const Command& b) { return a.Name < b.Name; });
    return out;
}

std::vector<std::string> CommandRegistry::FuzzyMatch(const std::string& query, size_t limit) const {
    std::vector<std::pair<int, std::string>> scored;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        scored.reserve(byName_.size());
        for (const auto& kv : byName_) {
            const int s = FuzzyScore(query, kv.first);
            if (s > 0) {
                scored.emplace_back(s, kv.first);
            }
        }
    }
    std::sort(scored.begin(), scored.end(),
              [](const std::pair<int, std::string>& a, const std::pair<int, std::string>& b) {
                  if (a.first != b.first)
                      return a.first > b.first;
                  return a.second < b.second;
              });
    std::vector<std::string> out;
    out.reserve(std::min(scored.size(), limit));
    for (size_t i = 0; i < scored.size() && i < limit; ++i) {
        out.push_back(scored[i].second);
    }
    return out;
}

// --- Param validation / coercion ---------------------------------------------

namespace {

// Nothing but whitespace after the number: "60min" is not 60 (#3110).
bool OnlyWhitespaceFrom(const std::string& text, std::size_t pos) {
    return text.find_first_not_of(" \t\r\n", pos) == std::string::npos;
}

// A number typed as text. `parse` is std::stoll or std::stod behind one signature; both throw on a text without one.
template <typename Parse> bool CoerceNumberText(const std::string& text, Parse parse, nlohmann::json& out) {
    try {
        std::size_t end = 0;
        const auto value = parse(text, &end);
        if (!OnlyWhitespaceFrom(text, end)) {
            return false;
        }
        out = value;
        return true;
    } catch (const std::exception& ex) {
        LOG_DEBUG("CommandRegistry: not a number: %s", ex.what());
        return false;
    }
}

// For a ParamSpec::JsonArray argument.
bool CheckJsonArray(const nlohmann::json& value, bool orString, std::string& outErr) {
    if (!value.is_array() && !(orString && value.is_string())) {
        outErr = "expected a JSON array";
        return false;
    }
    return true;
}

bool CoerceJsonValue(const nlohmann::json& in, ParamType type, nlohmann::json& out, std::string& outErr) {
    switch (type) {
    case ParamType::String: {
        if (in.is_string()) {
            out = in;
            return true;
        }
        // A NaN (0/0 in Lua) would become the text "null".
        const bool finite = !in.is_number_float() || std::isfinite(in.get<double>());
        if ((in.is_number() && finite) || in.is_boolean()) {
            out = in.dump();
            return true;
        }
        outErr = "expected string";
        return false;
    }
    case ParamType::Int: {
        if (in.is_number_integer()) {
            out = in;
            outErr = "expected integer (out of range)"; // read only on failure
            return json_parse_util_detail::FitsInt64(in);
        }
        if (in.is_string()) {
            outErr = "expected integer (parse failed)";
            const auto parse = [](const std::string& s, std::size_t* end) { return std::stoll(s, end); };
            return CoerceNumberText(in.get<std::string>(), parse, out);
        }
        if (in.is_number_float()) {
            // Casting a double outside long long's range (or NaN) is undefined behaviour.
            const double d = in.get<double>();
            if (!json_parse_util_detail::TruncatesIntoInt64(d)) {
                outErr = "expected integer (out of range)";
                return false;
            }
            out = static_cast<long long>(d);
            return true;
        }
        outErr = "expected integer";
        return false;
    }
    case ParamType::Number: {
        if (in.is_number()) {
            out = in;
            return true;
        }
        if (in.is_string()) {
            outErr = "expected number (parse failed)";
            const auto parse = [](const std::string& s, std::size_t* end) { return std::stod(s, end); };
            return CoerceNumberText(in.get<std::string>(), parse, out);
        }
        outErr = "expected number";
        return false;
    }
    case ParamType::Bool: {
        if (in.is_boolean()) {
            out = in;
            return true;
        }
        if (in.is_string()) {
            const std::string s = in.get<std::string>();
            if (s == "true" || s == "1" || s == "yes" || s == "y") {
                out = true;
                return true;
            }
            if (s == "false" || s == "0" || s == "no" || s == "n") {
                out = false;
                return true;
            }
            outErr = "expected bool (true/false/1/0/yes/no)";
            return false;
        }
        if (in.is_number_integer()) {
            out = (in.get<long long>() != 0);
            return true;
        }
        outErr = "expected bool";
        return false;
    }
    case ParamType::Json: {
        if (in.is_string()) {
            // Bounded SAX parse: a string-typed Json arg is untrusted — it reaches here from
            // CLI, MCP, Lua, or the palette. The recursive json::parse stack-overflows on a
            // deeply-nested string before any try/catch can fire; ParseBounded caps depth,
            // nodes, and bytes, and never throws.
            std::string perr;
            nlohmann::json parsed = json_safe::ParseBounded(in.get<std::string>(), perr);
            if (!perr.empty()) {
                outErr = std::string("expected JSON (") + perr + ")";
                return false;
            }
            out = std::move(parsed);
            return true;
        }
        out = in;
        return true;
    }
    }
    outErr = "unknown param type";
    return false;
}

// Param validation plus coercion plus defaults. On failure it fills the failure result and
// returns false. On success it fills the resolved-args object and returns true.
bool ValidateAndResolveArgs(const Command& snapshot, const nlohmann::json& args, nlohmann::json& argsResolved,
                            CommandResult& outFailure) {
    argsResolved = (args.is_object() ? args : nlohmann::json::object());
    for (const ParamSpec& p : snapshot.Params) {
        // An empty Lua table converts to {}. It counts as null, never as []: an empty list can mean "clear it".
        if (p.JsonArray && argsResolved.contains(p.Name) && argsResolved[p.Name].is_object() &&
            argsResolved[p.Name].empty()) {
            argsResolved[p.Name] = nullptr;
        }
        if (!argsResolved.contains(p.Name) || argsResolved[p.Name].is_null()) {
            if (p.Required) {
                CommandResult r =
                    CommandResult::Failure(ErrorCode::MissingRequiredArg,
                                           "Missing required argument '" + p.Name + "' for '" + snapshot.Name + "'.",
                                           "Pass --" + p.Name + "=<value>.");
                r.Error.Details = std::make_shared<nlohmann::json>(nlohmann::json{{"param", p.Name}});
                outFailure = std::move(r);
                return false;
            }
            if (p.Default && !p.Default->is_null()) {
                argsResolved[p.Name] = *p.Default;
            }
            continue;
        }
        nlohmann::json coerced;
        std::string err;
        if (!CoerceJsonValue(argsResolved[p.Name], p.Type, coerced, err) ||
            (p.JsonArray && !CheckJsonArray(coerced, p.JsonArrayOrString, err))) {
            CommandResult r = CommandResult::Failure(ErrorCode::ValidationError, "Argument '" + p.Name + "' for '" +
                                                                                     snapshot.Name + "': " + err + ".");
            r.Error.Details = std::make_shared<nlohmann::json>(nlohmann::json{{"param", p.Name}, {"reason", err}});
            outFailure = std::move(r);
            return false;
        }
        if (!p.Enum.empty() && coerced.is_string()) {
            const std::string s = coerced.get<std::string>();
            bool ok = false;
            for (const std::string& e : p.Enum) {
                if (e == s) {
                    ok = true;
                    break;
                }
            }
            if (!ok) {
                CommandResult r = CommandResult::Failure(
                    ErrorCode::ValidationError, "Argument '" + p.Name + "' must be one of the allowed enum values.");
                r.Error.Details =
                    std::make_shared<nlohmann::json>(nlohmann::json{{"param", p.Name}, {"allowed", p.Enum}});
                outFailure = std::move(r);
                return false;
            }
        }
        std::string boundsErr;
        nlohmann::json boundsDetail = nlohmann::json::object();
        if (!ParamValueWithinBounds(p, coerced, boundsErr, boundsDetail)) {
            CommandResult r = CommandResult::Failure(
                ErrorCode::ValidationError, "Argument '" + p.Name + "' for '" + snapshot.Name + "' " + boundsErr + ".");
            boundsDetail["param"] = p.Name;
            r.Error.Details = std::make_shared<nlohmann::json>(std::move(boundsDetail));
            outFailure = std::move(r);
            return false;
        }
        argsResolved[p.Name] = std::move(coerced);
    }
    return true;
}

} // namespace

CommandResult CommandRegistry::Dispatch(const std::string& name, const nlohmann::json& args,
                                        const CommandContext& ctx) {
    // A command from any source means someone is driving the app, even with its window unfocused
    // (an agent over MCP/CLI) — keep background-idle gating off (AppActivity.h).
    smatchet::activity::NoteActivity(std::chrono::steady_clock::now());

    // (1) resolve + copy under lock so handler reentrancy is safe.
    Command snapshot;
    bool found = false;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        const Command* c = FindHoldingLock(name);
        if (c) {
            snapshot = *c;
            found = true;
        }
    }

    // (2) unknown-command path — populate fuzzy suggestions.
    if (!found) {
        std::vector<std::string> suggestions = FuzzyMatch(name, 3);
        CommandResult r = CommandResult::Failure(ErrorCode::UnknownCommand, "No command named '" + name + "'.",
                                                 suggestions.empty() ? std::string()
                                                                     : ("Did you mean '" + suggestions.front() + "'?"),
                                                 std::move(suggestions));
        return r;
    }

    // (3) param validation + coercion + defaults.
    nlohmann::json argsResolved;
    {
        CommandResult validationFailure;
        if (!ValidateAndResolveArgs(snapshot, args, argsResolved, validationFailure)) {
            return validationFailure;
        }
    }

    // (4) destructive guard (dry-run bypasses). Source-aware: the gate is uniform
    // (no source bypasses confirm — see RequiresExplicitConfirm), but a destructive
    // command from a non-UI automation source (CLI/MCP/Lua) is audit-logged whether
    // it is blocked or proceeds, so token/handle-driven destructive automation is
    // traceable (security audit 2026-06-13 #2/#3, Pillar-3/observability).
    if (snapshot.Destructive && IsAutomationSource(ctx.Source)) {
        LOG_WARN("CommandRegistry: destructive command '%s' from automation source=%s confirmed=%d dryRun=%d",
                 snapshot.Name.c_str(), CommandSourceString(ctx.Source), ctx.ConfirmedDestructive ? 1 : 0,
                 ctx.DryRun ? 1 : 0);
    }
    // Before the confirm gate: confirming cannot help, so do not ask for it.
    if (RefusesLuaOverMcp(ctx.Source, snapshot.EvaluatesLua, ctx.McpLuaAllowed)) {
        LOG_WARN("CommandRegistry: '%s' refused over MCP: mcpAllowLuaExecution is off", snapshot.Name.c_str());
        return CommandResult::Failure(
            ErrorCode::HandlerError,
            "Command '" + snapshot.Name +
                "' runs Lua and is disabled over MCP by configuration "
                "(mcpAllowLuaExecution is off).",
            "Run it from the command palette. A person can turn on 'Allow MCP run_lua tool' in "
            "Preferences: an MCP client then has the run_lua tool, and the command line can "
            "run this command with --spawn.");
    }
    if (RequiresExplicitConfirm(ctx.Source, snapshot.Destructive, ctx.ConfirmedDestructive, ctx.DryRun)) {
        CommandResult r =
            CommandResult::Failure(ErrorCode::ConfirmRequired,
                                   "Command '" + snapshot.Name + "' is destructive and requires explicit confirmation.",
                                   "Re-run with --yes (or --dry-run to preview).");
        return r;
    }

    // (4b) local-user-only guard. After the confirm guard, so an unconfirmed destructive call still
    // gets the same confirm-required answer as any other; a confirmed one is refused here, because
    // the caller confirming its own call is the thing this stops. A dry run is refused too.
    if (snapshot.LocalUserOnly && IsRemoteControl(ctx)) {
        LOG_WARN("CommandRegistry: refused local-user-only command '%s' from source=%s", snapshot.Name.c_str(),
                 CommandSourceString(ctx.Source));
        return CommandResult::Failure(
            ErrorCode::Forbidden, "Command '" + snapshot.Name + "' can only be run by the person using this computer.",
            "Run it from the command palette, or from the command line with --spawn. It is not available "
            "to MCP clients (a command line attached to an open window included) or to Lua scripts, and "
            "no flag changes that.");
    }

    // (5) dry-run-unsupported guard.
    if (ctx.DryRun && !snapshot.DryRunSupported) {
        CommandResult r = CommandResult::Failure(
            ErrorCode::DryRunUnsupported, "Command '" + snapshot.Name + "' does not support --dry-run.",
            snapshot.Destructive ? std::string() : std::string("Read-only commands have nothing to preview."));
        return r;
    }

    // (6) invoke (lock released).
    CommandResult r;
    try {
        // The audit trail must not take what an MCP client writes for the user's own. A script has its own scope
        // already.
        const FieldEditAuditSource::ScopedOverride attribution(
            ctx.Source == CommandSource::Mcp ? FieldEditAuditSource::kMcp : FieldEditAuditSource::Current());
        r = snapshot.Handler(argsResolved, ctx);
    } catch (const std::exception& e) {
        r = CommandResult::Failure(ErrorCode::HandlerError,
                                   std::string("Handler for '") + snapshot.Name + "' threw: " + e.what());
    } catch (...) {
        LOG_ERROR("CommandRegistry::Dispatch: handler '%s' threw unknown exception", snapshot.Name.c_str());
        r = CommandResult::Failure(ErrorCode::HandlerError,
                                   std::string("Handler for '") + snapshot.Name + "' threw (unknown).");
    }

    // Successful dispatch is worth recording — failed dispatches aren't (don't pollute recents on typo).
    if (r.Ok && ctx.RecordRecent) {
        RecordRecent(snapshot.Name);
    }
    return r;
}

void CommandRegistry::RecordRecent(const std::string& name) {
    std::lock_guard<std::mutex> lk(mutex_);
    for (auto it = recents_.begin(); it != recents_.end(); ++it) {
        if (*it == name) {
            recents_.erase(it);
            break;
        }
    }
    recents_.push_front(name);
    const size_t recentsMax = static_cast<size_t>(limits::Get().CommandRecentsMax);
    while (recents_.size() > recentsMax) {
        recents_.pop_back();
    }
}

std::vector<std::string> CommandRegistry::Recents(size_t limit) const {
    std::lock_guard<std::mutex> lk(mutex_);
    std::vector<std::string> out;
    out.reserve(std::min(recents_.size(), limit));
    for (const std::string& n : recents_) {
        if (out.size() >= limit)
            break;
        out.push_back(n);
    }
    return out;
}

// Top-level key of the merged config JSON that holds the recent command names, newest first.
static const char* const kRecentsConfigKey = "command_recents";

// Where the recents lived before they moved into the config file; read once, never written.
static std::string LegacyRecentsPath() { return ConfigManager::GetUserDataDirectory() + "cmd_recents.json"; }

// The legacy file's document, or null when it is missing or unreadable.
static nlohmann::json ReadLegacyRecents() {
    const std::unique_ptr<std::FILE, int (*)(std::FILE*)> f(std::fopen(LegacyRecentsPath().c_str(), "rb"),
                                                            &std::fclose);
    if (!f) {
        return nlohmann::json();
    }
    std::string content;
    char buf[512];
    std::size_t n = 0;
    // The recents list is a short array of strings (capped at CommandRecentsMax). Bound
    // the read at 64 KiB so a corrupt/hostile file can't balloon the heap before
    // the bounded parse — well above any legitimate recents document.
    constexpr std::size_t kRecentsReadCap = 64 * 1024;
    while (content.size() <= kRecentsReadCap && (n = std::fread(buf, 1, sizeof(buf), f.get())) > 0) {
        content.append(buf, n);
    }
    std::string parseErr;
    nlohmann::json j = json_safe::ParseBounded(content, parseErr);
    if (!parseErr.empty()) {
        LOG_DEBUG("CommandRegistry: recents JSON parse failed; starting empty");
        return nlohmann::json();
    }
    return j;
}

void CommandRegistry::SaveRecents() const {
    std::vector<std::string> snap;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (!persistRecents_) {
            return;
        }
        snap.assign(recents_.begin(), recents_.end());
    }
    smatchet::config_save::EnqueueConfigJsonKey(kRecentsConfigKey, nlohmann::json(snap));
}

void CommandRegistry::LoadRecents() {
    try {
        bool configUnreadable = false;
        const nlohmann::json config = ConfigManager::LoadMergedConfigJson(&configUnreadable);
        {
            std::lock_guard<std::mutex> lk(mutex_);
            persistRecents_ = !configUnreadable;
        }
        const auto it = config.is_object() ? config.find(kRecentsConfigKey) : config.end();
        const nlohmann::json names = it != config.end() ? *it : ReadLegacyRecents();
        if (!names.is_array()) {
            return;
        }
        std::lock_guard<std::mutex> lk(mutex_);
        recents_.clear();
        const std::size_t recentsMax = static_cast<std::size_t>(limits::Get().CommandRecentsMax);
        for (const auto& item : names) {
            if (item.is_string() && recents_.size() < recentsMax) {
                recents_.push_back(item.get<std::string>());
            }
        }
    } catch (const std::exception& e) {
        LOG_WARN("CommandRegistry: recent commands not loaded: %s", e.what());
    }
}

} // namespace cmd
} // namespace smatchet
