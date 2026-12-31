#pragma once

namespace FieldEditAuditSource {

/** Grid, ticket editor, annotate UI — default when no override is active. */
constexpr const char kUi[] = "ui";
/** Model Context Protocol (`run_lua`, registered MCP tools). */
constexpr const char kMcp[] = "mcp";
/** In-process Lua: automation batch, hooks setup/reload, console actions, custom windows. */
constexpr const char kLua[] = "lua";
/** A pass that sends queued writes: it runs on its own schedule, so the row that queued a write names who made it. */
constexpr const char kReplay[] = "replay";
/** Smatchet itself: a change that nobody asked for, such as a migration at startup. */
constexpr const char kApp[] = "app";

/** Thread-local initiator (default `kUi`): the `caller` of every audit row this thread appends. */
const char* Current();

/** Push `source` (one of the constants above) for this scope; nested scopes stack. */
struct ScopedOverride {
    explicit ScopedOverride(const char* source);
    ~ScopedOverride();
    ScopedOverride(const ScopedOverride&) = delete;
    ScopedOverride& operator=(const ScopedOverride&) = delete;
};

} // namespace FieldEditAuditSource
