#ifndef CONFIG_MANAGER_H
#define CONFIG_MANAGER_H

// Public surface of the Smatchet config persistence layer. The implementation lives in
// Source/Core/src/ConfigManager.cpp.
// Build-time win: this header pulls only <nlohmann/json_fwd.hpp> (a ~75 LOC forward-decl
// header) instead of the full <nlohmann/json.hpp> (~30 k LOC of templated code). Every TU
// that needs a TrackerConfig field used to pay the json.hpp parse cost; now only the few
// TUs that actually construct/parse json values (this .cpp, plus call sites that compose
// `nlohmann::json` directly) include the full header.
// Friend serializers (CommentTemplate::to_json / from_json) are declared here and defined
// in the .cpp — nlohmann's adl_serializer finds them via ADL from any TU that includes
// this header and uses j["…"] = config.QuickCommentTemplates.

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "AiTypes.h"
#include "KeybindingsConfig.h"
#include "LinearAccount.h"
#include "TunableLimits.h"
#include "LuaScriptConsent.h" // LuaScriptApproval — pure, nlohmann-free (keeps this header light)
#include "SmatchetDefaults.h"
#include "SmatchetResult.h" // VoidResult (SetStoragePreference)
#include "SmatchetThemeIds.h"
#include "SmatchetUiModeIds.h"
#include "ToolbarConfig.h"

struct CommentTemplate {
    std::string Id;
    std::string Title;
    std::string Text;
    /// Description templates only: the project key the template is offered for (case-insensitive). Empty → every
    /// project. JSON `project_key`, written only when non-empty; older builds ignore it.
    std::string ProjectKey;

    // Bodies in ConfigManager.cpp — declaration is sufficient for ADL lookup at call sites.
    friend void to_json(nlohmann::json& j, const CommentTemplate& t);
    friend void from_json(const nlohmann::json& j, CommentTemplate& t);
};

inline std::vector<CommentTemplate> GetDefaultQuickCommentTemplates() {
    return {
        {"need_repro", "Need repro details",
         "Need reproduction details for {key}:\n- Repro steps\n- Expected vs actual result\n- Branch / CL / build\n- "
         "Environment details",
         ""},
        {"need_logs", "Need logs / diagnostics",
         "Please attach diagnostic data for {key}:\n- Relevant logs\n- Callstack / crash context\n- Local repro notes",
         ""},
        {"handoff", "Triage handoff summary",
         "Triage handoff for {key}:\n- Current owner: \n- Next action: \n- ETA: \n- Blockers:", ""}};
}

inline std::vector<CommentTemplate> GetDefaultAnnotateCommentTemplates() {
    return {
        {"need_repro", "Need repro details", "Need repro details for {key} (annotate context: {path}:{line}, CL {cl}).",
         ""},
        {"need_logs", "Need logs / diagnostics",
         "Please attach logs/diagnostics for {key} to continue triage.\nReference: {function} @ {path}:{line}.", ""},
        {"handoff", "Triage handoff summary",
         "Triage handoff for {key}:\n- Suggested owner: {user}\n- Suspect location: {function} ({path}:{line})\n- CL: "
         "{cl}",
         ""}};
}

/// Built-in description templates (offered when the config has no `description_templates` key). No placeholders:
/// the text is inserted as is.
inline std::vector<CommentTemplate> GetDefaultDescriptionTemplates() {
    return {{"bug_report", "Bug report",
             "## Steps to reproduce\n1. \n\n## Expected result\n\n## Actual result\n\n## Environment\n- Build: \n- "
             "Platform: ",
             ""},
            {"task", "Task", "## Goal\n\n## Acceptance criteria\n- [ ] ", ""}};
}

namespace smatchet {
namespace config_detail {
struct ConfigOverrides; // ConfigManager_Internal.h
struct ConfigBaseline;  // ConfigManager_Internal.h
} // namespace config_detail
} // namespace smatchet

struct JiraBackendInstance {
    std::string Domain;
    std::string Email;
    std::string ApiToken;
    // In-memory only: the stored token when this machine could not decrypt it. A save writes it back while ApiToken is
    // empty.
    std::string UnreadableToken;
};

/// A stored key that this machine could not decrypt: its name in the settings file and its encrypted value there.
struct UnreadableSecret {
    std::string Key;
    std::string Ciphertext;
};

struct TrackerConfig {
    // Set by Load when the config file exists but could not be read, so these values are defaults, not the user's
    // (#2646). Never persisted. An image that carries it is never written: the file may be readable again by then,
    // and the write would replace every setting and secret in it.
    bool FromUnreadableFile = false;

    std::string DbPath = SmatchetDefaults::kDefaultDbPath;
    std::string Domain;   // e.g., "yourcompany.atlassian.net" — live resolved origin
    std::string Email;    // e.g., "dev@company.com" — live resolved (inherit from first if extra)
    std::string ApiToken; // Your Atlassian API Token — live resolved (inherit from first if extra)

    // Extra Jira Cloud/Server origins. Index 0 is the first instance (persisted as the
    // top-level domain/email/token keys). [1+] are additional sites; empty Email/ApiToken
    // inherit from [0] at resolve time. ActiveJiraDomain selects which origin Views - Jira
    // and the live JiraClient talk to (empty = [0]).
    std::vector<JiraBackendInstance> JiraBackends;
    std::string ActiveJiraDomain;

    // In-memory only. `Load` left the stored ApiToken / PlaneApiKey out because it was saved for another site than
    // Domain / PlaneUrl now names. A save then keeps the stored one instead of writing the empty value over it.
    // Whoever accepts a new token from the user clears the flag, so that removing that one later removes it.
    bool ApiTokenWithheld = false;
    bool PlaneApiKeyWithheld = false;

    // In-memory only. The stored keys `Load` could not decrypt; their fields above are empty. A save leaves such a key
    // in the file while its field is still empty and the file still holds the same encrypted value.
    std::vector<UnreadableSecret> UnreadableSecrets;

    // In-memory only. What `Load` took from the environment or the command line instead of the file; null when nothing.
    // A save keeps the file's value of each such setting that still has the overriding value. Travels with a copy.
    std::shared_ptr<const smatchet::config_detail::ConfigOverrides> Overrides;

    // In-memory only. What this config held when it was loaded or last saved, without secrets; null unless it is from a
    // load. A save uses it to keep what another instance changed in the file and this config did not (DAT-07). Copies
    // share it: a save of one settles it for all.
    std::shared_ptr<smatchet::config_detail::ConfigBaseline> Baseline;

    // Tracker Type: "Jira" or "Plane"
    std::string TrackerType = SmatchetDefaults::kDefaultBackendType;

    // Plane.so specific configuration
    std::string PlaneUrl;           // API origin: https://api.plane.so (no path); https://app.plane.so normalized
    std::string PlaneWorkspaceSlug; // e.g. "my-workspace"
    std::string PlaneApiKey;        // Plane API Key

    // GitHub-as-tracker configuration (docs/plans/shipped/github-tracker-backend.md).
    // Tracker-role only — independent from the deleted agentic flow's old GitHubPat.
    // PAT is DPAPI-encrypted on Win32 (same code path as AiApiKey); base URL defaults
    // to api.github.com; owner/repo carry the active repository the tracker views.
    std::string GitHubPat;     // Personal Access Token (DPAPI-encrypted on Win32)
    std::string GitHubBaseUrl; // e.g. https://api.github.com or https://<enterprise>/api/v3
    std::string GitHubOwner;   // e.g. "alexandrosk0"
    std::string GitHubRepo;    // e.g. "Smatchet"
    // Projects v2 board number under GitHubOwner — the N in the board URL
    // github.com/orgs/OWNER/projects/N. 0 = no board, which keeps every
    // projects-v2 code path off (docs/plans/shipped/github-projects-v2-fields.md).
    int GitHubProjectNumber = 0;

    // Linear-as-tracker configuration (Slice 1 of docs/plans/linear-tracker-backend.md).
    // GraphQL-only backend; personal API key is DPAPI-encrypted on Win32 (same code path as
    // GitHubPat). Base URL defaults to the public GraphQL endpoint; team id/key carry the active
    // Linear team the tracker views (Smatchet's draft scope rides the existing ProjectKey
    // plumbing but the user-facing Linear UI says "Team").
    std::string LinearApiKey;                                     // Personal API Key (DPAPI-encrypted on Win32)
    std::string LinearBaseUrl = "https://api.linear.app/graphql"; // GraphQL POST endpoint
    std::string LinearTeamId;                                     // Linear team UUID
    std::string LinearTeamKey;                                    // Linear team key, e.g. "ENG"
    std::string LinearWorkspaceUrl;                               // optional workspace URL / display hint
    // Whose Linear keys are whose, the one used last at the end. Only ConfigManager::RememberLinearAccount changes the
    // saved list; a whole save leaves it alone.
    std::vector<smatchet::linear_account::LinearAccount> LinearAccounts;

    // "Log a Bug" reporter (docs/plans/shipped/log-a-bug-github.md). Bug + (phase-2)
    // crash reports go to ONE fixed dev GitHub repo, independent of the active
    // tracker. owner/repo + assets target + hotkey config below.
    // Relay mode (preferred for EXTERNAL distribution): when BugReportRelayUrl is
    // set, the app POSTs the report to a server-side relay that holds the GitHub
    // token — no token ships in the binary. Relay mode overrides the direct
    // owner/repo/PAT path below. BugReportRelayKey is a low-value shared access
    // key (NOT a GitHub credential; rate-limited + rotatable server-side), safe
    // to bundle. See tools/bug-report-relay/.
    // Seeded with the project relay so a FRESH INSTALL can submit bug/crash
    // reports with zero setup; clear bugreport_relay_url in smatchet_config.json to
    // disable relay mode and fall through to the direct owner/repo/PAT path.
    std::string BugReportRelayUrl = SmatchetDefaults::kDefaultBugReportRelayUrl;
    std::string BugReportRelayKey = SmatchetDefaults::kDefaultBugReportRelayKey;
    std::string BugReportGitHubOwner;   // dev-repo owner; empty disables direct submit
    std::string BugReportGitHubRepo;    // dev-repo name
    std::string BugReportGitHubBaseUrl; // empty -> api.github.com; must be set when GitHubBaseUrl is another server
    std::string BugReportAssetsRepo;    // "owner/repo" for screenshot uploads; empty -> reuse issue repo
    // PAT resolution order: env SMATCHET_BUGREPORT_GITHUB_TOKEN -> BugReportGitHubPat
    // (read/written ONLY when BugReportPersistPat == true). The tracker GitHubPat is
    // intentionally NOT used by the bug reporter (separate, personal credential).
    // BugReportGitHubPat is a secret — DPAPI-encrypted on Win32, same path as GitHubPat.
    bool BugReportPersistPat = false;
    std::string BugReportGitHubPat;
    std::string BugReportHotkey = "Ctrl+Shift+B";
    bool BugReportHotkeyEnabled = true;
    bool BugReportScreenshotDefault = true;

    // JQL used when querying Jira; defaults to issues assigned to the current user.
    std::string JqlQuery = "assignee=currentUser()";
    // Jira field keys to extract and cache (e.g. customfield_12345, duedate).
    std::vector<std::string> SelectedFields;
    // When true, show tooltips on hover when grid field text overflows (clipped or multiline).
    // Exposed in Preferences -> Editing -> Grid behaviour.
    bool EnableFieldOverflowTooltips = true;
    // When true (default), single click on a grid cell starts editing. False requires double-click.
    // Exposed in Preferences -> Editing -> Grid behaviour.
    bool SingleClickToEditGridCells = true;
    // What a number with no unit means in a time field ("90"): minutes (false, Jira's default) or hours.
    // Exposed in Preferences -> Editing -> Time estimates.
    bool BareDurationIsHours = false;
    // When true (default), hovering any cell in a grid row tints the whole row so it's easy to
    // tell which row an ID/field belongs to. False restores the old per-cell hover highlight only.
    // Exposed in Preferences -> Editing -> Grid behaviour.
    bool HighlightGridRowOnHover = true;
    // When true (default), each sync also fetches the parent issues that the streamed rows
    // reference but the view's query did not return (multi-hop, up to 16 levels) and the
    // children of the streamed rows, so the story-group tree is complete. Off skips both
    // top-ups: missing parents stay absent, their children render as top-level rows, and
    // descendants the query did not match are not loaded. Exposed in Preferences -> Editing ->
    // Grid behaviour.
    bool LoadParentIssues = true;
    // Delta reload (docs/plans/active/delta-sync.md): when true (default) a refresh lists the view's tickets
    // with their last-updated stamps and downloads only the ones that changed; the rest come from the local
    // cache. Off restores the full re-download on every refresh (the kill switch). Exposed in Preferences ->
    // Editing -> Grid behaviour.
    bool DeltaSyncEnabled = true;
    // A cached ticket older than this many seconds is downloaded again even when its stamp is unchanged:
    // values copied from OTHER issues (parent summary, link status, sprint, display names) change without
    // moving the ticket's own stamp. Clamped to [300, 604800] at load. Default 6 hours.
    int DeltaSyncMaxRowAgeSec = 21600;
    // The saved field catalog is used as is, with no live fetch at startup, while it is younger than this many
    // seconds (the grid shows it with a "saved" cue and refetches when it expires). Clamped to [300, 2592000]
    // at load. Default 12 hours.
    int FieldCatalogRefreshTtlSec = 43200;
    // A saved lookup row (project list, project components) younger than this many seconds is served without a
    // live fetch. Default 0 = off: the project list and components always go live when the tracker is reachable
    // (the offline-first contract). 60..2592000 opts in; any other non-zero value is clamped into that range.
    int LookupCacheTtlSec = 0;
    // When true, the long-text edit modal opens in Preview mode; when false (default) it opens in
    // Edit mode. Either way Ctrl+P still cycles Edit/Split/Preview at runtime.
    // Exposed in Preferences -> Editing -> Grid behaviour.
    bool DefaultLongTextEditorPreview = false;
    // When true, tracker-changing actions are disabled. Defaults on only for first launch with no setup config.
    bool ReadOnlyMode = false;
    // True after at least one AuthenticatedReachable probe / live request has been observed.
    // Until then, the main UI is locked to Preferences -> Tracker so the user can finish setup.
    bool BackendHasBeenReachable = false;
    // Wheel ticks at top/bottom before vertical wheel reroutes to horizontal grid scroll.
    // Exposed in Preferences -> Editing -> Grid behaviour.
    int GridEndWheelSwallowsBeforeHorizontal = 15;
    // Main window state restored at launch. X/Y == -1 means "unset; use OS default centring".
    int WindowX = -1;
    int WindowY = -1;
    int WindowWidth = 1280;
    int WindowHeight = 720;
    bool WindowMaximized = false;
    // Max distinct projects retained in the on-disk field catalog cache; LRU evicted past cap.
    // 0/negative falls back to the in-cache default (16).
    int FieldCatalogCacheMaxProjects = 16;
    // User-tunable caps / timeouts / cache sizes (Config/TunableLimits.h is the single table of keys,
    // defaults and clamp ranges). Persisted as the top-level "limits" object; missing keys keep
    // their defaults, out-of-range values are clamped at load. Load() publishes the result to
    // smatchet::limits::Get(), which the call sites read.
    smatchet::limits::LimitsConfig Limits;
    // multi-grid-tabs Slice 5a (plan item 21): max HIDDEN grid panes that may retain an in-memory
    // ticket snapshot before the LRU cap frees the least-recently-visible one (its rows survive in
    // tickets_v2 — re-showing re-seeds). Visible/focused panes are never evicted. 0/negative falls
    // back to the default (4).
    int HiddenPaneResidentCap = 4;
    // Restores Tools -> Preferences window visibility on launch.
    bool ShowPreferencesWindow = false;
    // Restores Workspace -> Views & Queries window visibility on launch.
    bool ShowViewsDashboardWindow = true;
    // Restores Inspect -> Performance Monitor window visibility on launch.
    bool ShowPerformanceWindow = false;
    // Restores Inspect -> Runtime Log window visibility on launch.
    bool ShowLogWindow = false;
    // Vsync on the standalone GL swapchain, applied live via the smatchet::vsync
    // hub. Boot precedence: SMATCHET_FPS_VSYNC env, then the launch flag, then this.
    bool VsyncEnabled = true;
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    // Restores Automation -> Scripts & Actions window visibility on launch.
    bool ShowLuaAutomationWindow = false;
#endif
    // Minimum log level: trace, debug, info, warn, error (see Logger::ParseLogLevelString).
    std::string LogMinLevel = "info";
    // When true, tracker backends log truncated HTTP response bodies at Trace.
    bool LogTrackerHttpBodies = false;
    // When true, P4Annotate logs truncated p4 stdout at Trace (plus stderr on non-zero exit).
    bool LogP4Io = false;
    // When true, MCP plugin HTTP server is started.
    bool McpEnabled = false;
    // MCP plugin listen port.
    int McpPort = SmatchetDefaults::Mcp::kDefaultPort;
    // When false (default), bind MCP to localhost only.
    bool McpAllowRemote = false;
    // Optional shared secret required via X-Smatchet-Token header.
    std::string McpAuthToken;
    // Off by default: allow MCP clients to execute Lua code/snippets through built-in run_lua tool.
    bool McpAllowLuaExecution = false;
    // Security hardening (ON by default): require the auth token even for loopback
    // (127.0.0.1) callers. A tokenless loopback MCP server is reachable by ANY local
    // process, which can drive the global command registry. Set false to restore the
    // legacy "any local process may call without a token" behavior.
    bool McpRequireTokenOnLoopback = true;
    // MCP tools/call token-bucket rate limit shared by the REST and JSON-RPC routes:
    // max burst (bucket capacity) and sustained refill per second. A non-positive
    // value on either disables the limit.
    int McpToolsCallRateBurst = 20;
    int McpToolsCallRateRefillPerSec = 5;
    // Field ids that MCP /list_tickets and /search are allowed to export.
    // Empty = safe default subset (summary, status, priority, assignee, updated, created, labels, issuetype).
    std::vector<std::string> McpExportFields;
    /** Automation -> Agent Bridge (MCP)... window open on launch (like ShowPerformanceWindow). */
    bool ShowMcpServerWindow = false;
    /** Height of the copyable status/endpoints block; 0 = use default (line height × 18). */
    float McpServerInfoPanelHeightPx = 0.f;
    /** Height of the Recent actions copyable block. */
    float McpServerActivityPanelHeightPx = 140.f;
    // Allow Annotate Analysis to launch user-supplied custom `timelapse_cmd` / `change_cmd` templates.
    // Off by default: these run arbitrary programs; only enable if the config file is trusted.
    bool AnnotateAllowCustomCommands = false;

    // Default Jira issue type id for new-issue drafts when we can't infer one
    // from the last displayed ticket (e.g. empty grid). Jira numeric id (e.g. "10001").
    std::string DefaultIssueTypeId;
    // Display name fallback matching DefaultIssueTypeId (optional, shown in UI before first catalog fetch).
    std::string DefaultIssueTypeName;
    // Max concurrent in-flight POST /issue requests during bulk import.
    int ImportMaxConcurrent = 4;
    // Last directory picked in the bulk-import file dialog. Empty = use cwd.
    std::string LastImportDirectory;
    // Last directory picked in the bulk-export file dialog. Empty = use cwd.
    std::string LastExportDirectory;
    // Jira field ids copied from the last grid row when seeding a new-issue draft (+ New issue).
    std::vector<std::string> NewIssueInheritFieldIds;
    // Plane field ids copied from the last grid row when seeding a new-issue draft (+ New issue).
    std::vector<std::string> NewIssueInheritFieldIdsPlane;
    // GitHub field ids copied from the last grid row when seeding a new-issue draft (+ New issue).
    std::vector<std::string> NewIssueInheritFieldIdsGitHub;
    // Linear field ids copied from the last grid row when seeding a new-issue draft (+ New issue).
    std::vector<std::string> NewIssueInheritFieldIdsLinear;
    // One-shot migration flag: injects "issuetype" into both inherit lists for users who saved
    // their config before issuetype was added to the defaults. Persisted so the injection only
    // fires once — the user is free to remove "issuetype" again afterwards.
    bool MigratedInheritIssueTypeV1 = false;

    // Quick comment templates for context menus and annotate analysis
    std::vector<CommentTemplate> QuickCommentTemplates = GetDefaultQuickCommentTemplates();
    std::vector<CommentTemplate> AnnotateCommentTemplates = GetDefaultAnnotateCommentTemplates();
    /// Templates a new issue's description can start from (New Issue row, Quick Create). JSON
    /// `description_templates`; key absent → the built-ins, an empty array stays empty.
    std::vector<CommentTemplate> DescriptionTemplates = GetDefaultDescriptionTemplates();

    // First-run Lua script consent gate. A Scripts/*.lua file may only be executed once the
    // user has approved its exact content (path plus sha-256), so a teammate-shared or silently
    // dropped script cannot run the app's high-privilege Lua bindings unseen on the next
    // automation run, MCP invocation, or startup hook replay. ApprovedLuaScripts holds one
    // fingerprint per path; a content change re-blocks until re-approved. LuaScriptConsentInitialized
    // gates one-time seeding of scripts that already existed at upgrade time (so existing setups keep
    // working — see AppController init). LuaScriptConsentEnforced is the operator kill-switch
    // (default ON); it can also be forced off for a session via SMATCHET_LUA_CONSENT=off.
    std::vector<smatchet::lua_consent::LuaScriptApproval> ApprovedLuaScripts;
    bool LuaScriptConsentInitialized = false;
    bool LuaScriptConsentEnforced = true;

    // Customizable icon toolbar rendered below the main menu bar. Per-tracker append
    // lists live in ViewWorkspaceState::ToolbarAppend. See ToolbarConfig.h.
    ToolbarConfig Toolbar = ToolbarConfig::Default();

    // Rebindable global keyboard shortcuts dispatched through the command registry.
    // See KeybindingsConfig.h and docs/plans/shipped/keyboard-shortcuts-rebindable.md.
    KeybindingsConfig Keybindings = KeybindingsConfig::Defaults();
    // One-shot migration flag: folds the legacy BugReportHotkey / BugReportHotkeyEnabled
    // pair into the keybinding registry ("app.bug_report.open") so a user who customized
    // or disabled the bug-report shortcut before the rebindable registry landed keeps it.
    // Persisted so the fold fires once — afterwards the registry is authoritative.
    bool MigratedBugReportHotkeyV1 = false;
    // One-shot migration flag: seeds the menu-bar shortcut bindings (Zoom In/Out/Reset,
    // open-view, clear-selection, the new view reveals) into a config saved by an older
    // build. from_json replaces (not merges) the binding table, so without this an
    // upgrading user never receives the new defaults. Persisted so the seed fires once.
    bool MigratedMenuShortcutsV1 = false;
    // V2: seeds the Notifications reveal binding (view.toggle.notifications) added when
    // the bare `notifications` command id was renamed onto the view.toggle.* scheme.
    bool MigratedMenuShortcutsV2 = false;
    // One-shot migration flag: seeds the quick-create issue popup binding
    // ("issue.quick_create.open", Ctrl+Shift+T) into a config saved by an older build.
    // Same replace-not-merge rationale as MigratedMenuShortcutsV1; a user who later
    // removes the binding keeps it removed.
    bool MigratedQuickCreateHotkeyV1 = false;
    // One-shot migration flag: seeds the gesture-key bindings (ui.list.*, ui.splitter.*, view.panel.grow /
    // shrink) into a config saved by an older build. Same replace-not-merge rationale and the same
    // "a binding the user already has, or cleared after the seed, is left alone" contract.
    bool MigratedGestureKeysV1 = false;
    // One-shot migration flag: seeds the primary-action bindings added by the input UX audit
    // (preferences.search.focus, view.next, view.previous) into a config saved by an older build.
    // Same replace-not-merge rationale as MigratedMenuShortcutsV1; a binding the user already gave
    // one of those commands is kept, and a user who later removes one keeps it removed.
    bool MigratedActionKeysV1 = false;
    // One-shot migration flag: seeds the tab keys (pane.close, pane.new, pane.next, pane.prev, pane.focus
    // by position) into a config saved by an older build. Same contract as MigratedActionKeysV1.
    bool MigratedTabKeysV1 = false;
    /// One-shot seed of the grid column and sort-rule keys (migrated_grid_column_keys_v1).
    bool MigratedGridColumnKeysV1 = false;
    /// One-shot seed of the read-only tables' column keys, ui.table.* (migrated_table_column_keys_v1).
    bool MigratedTableColumnKeysV1 = false;
    // One-shot migration flag: seeds the app-wide action keys (view.refresh_active F5 / Ctrl+R and its
    // full-download row, issue.new_draft, view.save_active, view.save_as_new, view.dashboard.new_view and
    // .apply), adds Ctrl+K to a command-palette row that still holds only Ctrl+Shift+P, and drops an
    // untouched ui.open_view row (Ctrl+Shift+V became "paste as plain text"). Same contract as
    // MigratedTabKeysV1; a row the user changed or cleared is never touched.
    bool MigratedGlobalKeysV1 = false;
    /// One-shot seed of the Keyboard Shortcuts key, app.shortcuts.open on F1 and ? (migrated_shortcuts_help_v1).
    bool MigratedShortcutsHelpV1 = false;
    // One-shot migration flag: seeds the grid search focus binding ("grid.search.focus",
    // Ctrl+F and /) into a config saved by an older build. Same replace-not-merge rationale
    // as MigratedMenuShortcutsV1; a user who later removes the binding keeps it removed.
    bool MigratedGridSearchFocusHotkeyV1 = false;
    // One-shot migration flag: widens the zoom bindings from their single legacy combo
    // to the full alias set once a binding can hold several. Only a row still carrying
    // exactly the legacy default is widened, so a user's own zoom key survives.
    bool MigratedMultiHotkeyZoomV1 = false;
    // One-shot migration flag: adds Ctrl+MouseWheelUp/Down to zoom bindings still on
    // the post-V1 (pre-wheel) default alias set. Same "leave customised rows alone"
    // contract as V1.
    bool MigratedMultiHotkeyZoomV2 = false;
    // One-shot migration flag: retry after V2's exact-match miss. V2 only widens the
    // full pre-wheel snapshot and still sets its flag when it skips, so rows that
    // kept just the legacy primary (Ctrl+= / Ctrl+-) never got mouse-wheel. V3
    // appends the missing Defaults() aliases to a row that holds only the legacy
    // primary. Any other row (trimmed, custom, cleared, missing) stays untouched.
    bool MigratedMultiHotkeyZoomV3 = false;
    // One-time repair flag: in a config whose seed / widen migrations ran before they skipped a
    // chord another command already held, takes a seeded default chord off the seeded row when
    // another command holds it as a non-default (user) chord, erasing a row left with no combo
    // (RepairSeededChordCollisions, KeybindingsConfig.h). Only flags already true on disk make a
    // command eligible.
    bool RepairedMigratedChordCollisionsV1 = false;

    // "Create another" in the new-issue row and Quick Create: after a create the form stays open for the next issue.
    bool CreateAnotherIssue = false;

    // --- Quick-create issue popup: engine-context prefill toggles ---
    // Which host-engine snapshot fields (pushed by the Unreal plugin) are folded into the
    // quick-create description prefill. Each maps to a Preferences checkbox; missing snapshot
    // fields are skipped regardless. docs/plans/quick-create-issue-unreal-context.md.
    bool QuickCreateCtxEngineVersion = true;
    bool QuickCreateCtxProject = true;
    bool QuickCreateCtxPlatform = true;
    bool QuickCreateCtxLevel = true;
    bool QuickCreateCtxPieState = true;
    bool QuickCreateCtxSelectedActors = true;
    bool QuickCreateCtxLogTail = true;
    // Last-N Output Log lines embedded in the prefill; clamped to [1, 300] on load.
    int QuickCreateCtxLogLines = 50;

    // Custom suggestions and templates saved in smatchet_config.json
    std::vector<std::string> DurationSuggestions = {"15m", "30m", "1h", "2h", "4h", "8h", "1d", "2d", "1w"};
    std::vector<std::string> WorkLogCommentTemplates = {
        "Investigated and resolved the issue.", "Tested and verified on local environment.",
        "Refactored code and ran static analysis.", "Discussed with team and updated implementation.",
        "Wrote unit tests and verified all passing."};

    // Date formatting preferences
    std::string DateFormatOption = "compact";
    int DateCompactRelativeThresholdDays = 21;

    // View Field Picker height
    float ViewFieldPickerHeight = 220.0f;
    // Views editor sidebar (saved-view list) width, modern two-pane layout.
    float ViewsSidebarWidth = 220.0f;
    // Views editor: split between Available (left) and Selected (right) panes inside the Fields tab.
    float ViewsFieldsSplitRatio = 0.5f;

    // VS Code shell: dockspace node visibility (View menu toggles + shortcuts).
    bool ShowPrimarySideBar = true;
    bool ShowSecondarySideBar = false;
    bool ShowPanel = true;
    bool ShowStatusBar = true;
    bool StatusBarAutoHide = false;

    // UI density: controls ItemSpacing / FramePadding applied each frame.
    enum class UiDensity : int { Compact = 0, Normal = 1, Comfortable = 2 };
    UiDensity Density = UiDensity::Normal;

    // Panel dock position: Bottom (default) or docked to the Right side.
    enum class PanelPosition : int { Bottom = 0, Right = 1 };
    PanelPosition PanelDockSide = PanelPosition::Bottom;

    // Side bar orientation: true = right (VS Code default), false = left.
    bool PrimarySideBarOnRight = true;

    // --- Smatchet Assistant (AI) — Phase A' ---
    // AiProvider enum value persisted as int; unknown / out-of-range values clamp to 0 (OpenAi)
    // on Load so a future-version config opened by an older build degrades safely.
    int AiProviderKind = 0;
    // OpenAI (or OpenAI-compatible) API key. Persisted DPAPI-encrypted on Win32; legacy plaintext
    // `ai_api_key` keys from earlier exploratory builds are migrated on Load and erased on next Save.
    std::string AiApiKey;
    // Anthropic API key. Same DPAPI + legacy-migration shape as `AiApiKey`.
    std::string AiAnthropicApiKey;
    // DeepSeek API key. DeepSeek's wire is OpenAI-protocol-compatible
    // (`/v1/chat/completions`); the dedicated key field keeps the slot
    // round-tripping across provider switches so the user does not lose
    // credentials by flipping to / from another provider. Persisted
    // DPAPI-encrypted on Win32; legacy plaintext `ai_deepseek_api_key`
    // keys from any hand-edited config are migrated on Load and erased
    // on next Save. Same shape as `AiApiKey` / `AiAnthropicApiKey`.
    std::string AiDeepSeekApiKey;
    // Ollama native endpoint (e.g. http://localhost:11434). Stored verbatim — Phase D consumer.
    std::string AiOllamaBaseUrl;
    // Generic base URL for `OpenAi` / `OllamaOpenAiCompat`; empty means provider default
    // (`https://api.openai.com`). Stored verbatim — empty round-trips as empty.
    std::string AiBaseUrl;
    std::string AiModelOpenAi = "gpt-4o-mini";
    std::string AiModelAnthropic = "claude-sonnet-4-6";
    std::string AiModelOllama = "llama3";
    // DeepSeek base URL (empty = use built-in default `https://api.deepseek.com`).
    // Stored verbatim — same shape as `AiBaseUrl` for OpenAI. Kept as a separate
    // field so the URL round-trips across provider switches.
    std::string AiDeepSeekBaseUrl;
    // DeepSeek model identifier. Default `deepseek-chat`; the published catalog
    // (see AiModelCatalog) also lists `deepseek-reasoner` (reasoning-tuned).
    std::string AiModelDeepSeek = "deepseek-chat";
    /// Reasoning effort (OpenAI `reasoning_effort` parameter on o-series / reasoning-tuned
    /// models; LM Studio passes it through to local reasoning models such as Qwen3 / gemma-3).
    /// Allowed values: "auto" | "low" | "medium" | "high". "auto" means "do not send the
    /// parameter — let the server decide". One value for all providers; OpenAiClient leaves it
    /// out for OpenAI models without reasoning, and the Anthropic / Ollama clients never send it.
    std::string AiReasoningEffort = "auto";
    bool AssistantPanelOpen = false;
    // Historical floating-window width; deprecated since the panel was dock-integrated.
    // The field is still serialized (additive default load + round-trip) so v6 configs
    // can downgrade to an older build without losing other fields, but the dock node
    // now owns sizing — this value is no longer consulted at runtime.
    float AssistantPanelWidth = 380.0f;
    // When true, the assistant panel docks to the right secondary side bar instead of
    // the default left primary side bar. Toggled via the swap-side button in the
    // panel header.
    bool AssistantPanelOnSecondarySide = false;
    // Global agents.md path. Default-at-Load (not default-at-construct): when blank on Load
    // and a platform shared user-data dir is available, ConfigManager fills this with
    // `<shared>/agents.md`. Construct-time default would have made the empty/blank distinction
    // impossible — users who explicitly cleared the field would silently get the default back.
    std::string AgentsMdGlobalPath;
    std::string ProjectAgentsMdPath;
    // When true (and the explicit ProjectAgentsMdPath is empty), AgentsMdLoader walks up
    // from the process cwd looking for `agents.md` / `AGENTS.md`. Default off: users
    // running Smatchet from inside an unrelated repo (e.g. the Smatchet source tree
    // itself) otherwise pick up that project's `AGENTS.md` as their assistant prompt.
    bool AgentsMdAutoDiscoverProject = false;
    bool AssistantContextBlockSelection = true;
    bool AssistantContextBlockVisibleRows = true;
    bool AssistantContextBlockActiveTicket = true;
    bool AssistantContextBlockActiveView = true;
    // Default OFF: audit-trail blocks ship assignee emails, freeform comments, and custom-field
    // values via BackendAuditTrail::ReadRecentEvents to the configured AI provider. New users
    // opt-in explicitly via the Audit context chip in the AI assistant window. First-send consent modal
    // (per docs/self-improvement/categories/security.md 2026-05-17 P1) tracked separately.
    bool AssistantContextBlockAuditTrail = false;
    // First-send outbound-context consent latch (security.md 2026-05-17 P2). Default false so
    // the one-time modal (listing each `AssistantContextBlock*` + its measured bytes) fires
    // before the first AI turn; acknowledgement persists true. Gate: `ShouldRequireOutboundConsent`.
    bool AssistantOutboundConsentShown = false;
    /// Hard cap on persisted chat-history rows (excluding pinned messages, which are
    /// exempt from trim). Drives `LocalCacheManager::TrimChatMessages` after every
    /// successful append + caps the initial hydration window on first frame. Default
    /// 500 keeps the SQLite file small while preserving multi-day conversation depth.
    /// Per AGENTS.md "hold the schema-version bump until verified end-to-end" — the
    /// shipped config-schema bump for this feature happens when Phase 7 lands, not on
    /// every intermediate edit. (Phase 3 of ai-chat-claude-desktop-parity.)
    int AssistantHistoryMaxRows = 500;
    // When true, the Save button in Preferences > AI & Voice > Assistant runs a live
    // ProbeReachability probe before committing the Assistant section buffers. Static validation
    // (`AiPrefsValidator`) must still pass first; the probe is the live network /
    // auth check on top. Default on — surfaces credential mistakes at Save time
    // rather than at first-message time. Uncheck to commit offline-entered
    // credentials without contacting the provider.
    bool AiPrefsVerifyOnSave = true;
    // Custom-endpoint consent (SSRF / key-exfil defense-in-depth). Default false =
    // OpenAi / Anthropic requests are pinned to their canonical host
    // (api.openai.com / api.anthropic.com) and plain http:// to a non-loopback host
    // is rejected — a config-write attacker cannot silently repoint the key-bearing
    // POST. Enabling either (via Preferences > AI & Voice > Assistant, behind a one-time
    // consent modal) opts that provider into arbitrary hosts + cleartext http for
    // legitimate proxy / gateway setups (Azure OpenAI, LiteLLM, openrouter). A
    // pre-feature config that already carries a non-canonical AiBaseUrl is
    // grandfathered to true on Load so an upgrade never silently breaks a proxy.
    bool AiAllowCustomEndpointOpenAi = false;
    bool AiAllowCustomEndpointAnthropic = false;
    // The same consent for DeepSeek (api.deepseek.com) and for the local providers,
    // Ollama native and OpenAI-compatible, whose own host is this machine.
    bool AiAllowCustomEndpointDeepSeek = false;
    bool AiAllowCustomEndpointOllama = false;

#if defined(SMATCHET_WITH_WHISPER)
    // --- Whisper dictation (push-to-talk) — Phase A schema (additive; no schema bump). ---
    // See docs/plans/shipped/whisper-dictation.md § Config schema additions.
    // Runtime opt-in gate. Even when SMATCHET_WITH_WHISPER=ON the plugin stays
    // dormant (no mic access, no network, no model download) until this flips to
    // true via the first-run setup dialog (Phase C) or Preferences (Phase F).
    bool WhisperEnabled = false;
    // True once the user has seen and answered the first-run setup dialog (Phase C).
    // Set independently of WhisperEnabled — a user who chose "No thanks" has
    // SetupCompleted=true + Enabled=false; the dialog never reappears.
    bool WhisperSetupCompleted = false;
    // Informational record of the user's setup choice: "enabled", "disabled", or
    // "" (deferred — show dialog next launch). The active runtime gate is
    // WhisperEnabled; this field exists for UX readouts (Preferences) and audit.
    std::string WhisperSetupChoice;
    // Backend selection: "auto" (default — local if present, cloud fallback),
    // "local" (whisper.cpp only), or "cloud" (OpenAI Whisper API only).
    std::string WhisperMode = "auto";
    // Local model name (Phase C uses this to resolve <userData>/whisper/<name>.bin).
    std::string WhisperModel = "ggml-base.en";
    // Push-to-talk hotkey. Captured via the Preferences capture widget in Phase E.
    std::string WhisperHotkey = "Ctrl+Alt+Space";
    // OpenAI API key for /v1/audio/transcriptions. Persisted DPAPI-encrypted on
    // Win32; same legacy-plaintext migration shape as AiApiKey. Phase B consumer.
    // Falls back to AiApiKey only when this is empty AND AiProvider==OpenAi
    // (see docs/plans/shipped/whisper-dictation.md § API key fallback rule).
    std::string WhisperApiKey;
    // Unix epoch seconds stamped when the user actively clicked "Download +
    // enable" in the setup banner or the "Download" button in Preferences.
    // WhisperConsentGate::CanDownloadModel rejects any download whose stamp is
    // older than the freshness window (30 s by default). Enforces consent
    // invariant #2 ("no silent re-downloads, no resume-after-restart without
    // re-confirming") — see docs/plans/shipped/whisper-dictation.md § Consent
    // invariants. Persisted so a future Preferences "re-run setup" flow can
    // observe whether the user has ever consented.
    std::int64_t WhisperConsentTimestampSec = 0;
    // Phase F — language hint forwarded to whisper.cpp (`whisper_full_params.language`)
    // and to OpenAI's multipart `language` field. `"en"` selects English (default — the
    // ggml-*.en models are English-only anyway); `"auto"` (or empty) asks the backend
    // to autodetect from the 80+ supported language codes.
    std::string WhisperLanguage = "en";
    // Phase F — strip leading/trailing silence from captured PCM before insertion / upload.
    // Implementation in Source/Plugins/Whisper/SilenceTrim.cpp (peak-relative amplitude gate over
    // 100 ms windows). Off-by-default for users who prefer raw audio; on by default for new
    // installs because it tightens both latency (smaller cloud payload) and noise.
    bool WhisperTrim = true;
    // Phase F — hard cap on captured-clip length in seconds. 0 disables the cap; positive
    // values clamp the captured PCM (post-trim) to `WhisperMaxClipSec` seconds before the
    // worker dispatches transcription. Cap is clamped at <= 600 s (10 min) to guard
    // against runaway cloud cost (~$0.006/minute on OpenAI Whisper API).
    int WhisperMaxClipSec = 60;
    // Phase F — when true, a transcription that lands on the AI Assistant chat input AND
    // ends with sentence-final punctuation (".", "!", "?") triggers the same Send action
    // a user clicking the Send button would. Off-by-default; opt-in because hands-free
    // chat is a power-user shape and accidental sends are expensive.
    bool WhisperAutoSendOnPunctuation = false;
    // A quick tap of the hotkey keeps recording and the next press ends the clip; a longer hold
    // is push-to-talk either way.
    bool WhisperTapToToggle = false;
#endif

    // --- Transient UI state — not round-tripped through JSON. Reset on every launch. ---
    bool FullScreen = false;
    bool ZenMode = false;

    // Bumped to kCurrentLayoutSchemaVersion after the first VS-shell layout migration.
    // On first launch with an old imgui.ini the migration resets the dock layout, then
    // writes this field so subsequent launches skip the reset.
    int LayoutSchemaVersion = 0;

    // Font setting
    std::string SelectedFontName = "Segoe UI";
    // Chinese, Japanese and Korean glyphs from the system's fonts. Off: the files take about 50 MB of memory.
    bool CjkGlyphs = false;
    // Font size in points, used by View > Zoom In/Out/Reset.
    // Default + clamp range come from SmatchetDefaults::kFontSize*Pt (single source of truth).
    int FontSizePt = SmatchetDefaults::kFontSizeDefaultPt;
    // Active ImGui style palette, applied per-frame from View > Theme.
    // Fresh installs land on the bright ImGui-built-in dark palette. Existing users keep
    // whatever theme they previously persisted — ConfigManager::Load overwrites this default
    // with the string from disk, so a config with `"theme": "smatchet_dark"` round-trips
    // through to ThemeId::SmatchetDark unchanged.
    ThemeId Theme = ThemeId::ImGuiDefaultDark;
    // --- UI layout mode (Desktop / Mobile / Auto) + mobile-shell preferences. ---
    // Persisted via j["uiMode"] / j["mobileNav"] / j["mobileHome"] / j["mobileDensity"].
    // All brand-new optional keys with defaults → no LayoutSchemaVersion bump.
    // Auto (default) resolves to Desktop/Mobile by viewport width with hysteresis.
    UiMode UiMode = UiMode::Auto;
    // Ordered, possibly-filtered bottom-nav page list. SanitizeMobileNav guards a
    // corrupt/hand-edited value on load (drop-unknown / dedup / empty→default /
    // force-home-in-list / >=1-visible).
    std::vector<std::string> MobileNavPages = {"grid", "views", "log", "settings", "ai"};
    // Page shown first when the mobile shell opens; forced present in MobileNavPages.
    std::string MobileHomePage = "grid";
    // Touch hit-target density preset (drives ScaleAllSizes + font multiplier).
    MobileTouchDensity MobileTouchDensity = MobileTouchDensity::Comfortable;
    // Touchscreen handling, desktop and Android (docs/plans/shipped/touchscreen-support.md). Persisted via
    // j["touchInput"] ("auto" / "on" / "off"); unknown values load as Auto.
    TouchInputMode TouchInput = TouchInputMode::Auto;
    // Finger hold time that opens a context menu (seconds). Clamped to 0.3..1.5 where it is used
    // (SmatchetTouchGesturePure::ClampLongPressSeconds), so a hand-edited value cannot break input.
    float TouchLongPressSeconds = 0.5f;
    // UI localization preference (normalized to en-US or fr-FR).
    std::string UiLanguage = "en-US";
    // Standalone updater preferences.
    bool UpdateCheckEnabled = true;
    bool UpdateIncludePrerelease = false;
    std::string UpdateSkipVersion;
    std::string UpdateGithubRepo = "alexandrosk0/Smatchet";

    // --- User Info window (docs/plans/user-info-window.md) ---
    // Case-insensitive substring that marks a tracker user-group as "production"
    // (e.g. "prod"); empty disables the production-group highlight.
    std::string ProductionGroupKeyword;
    // How many days back the activity feed reaches. Clamped to >= 1 at load.
    int UserActivityDayWindow = 30;
    // Max submitted changes fetched per VCS source (p4 changes -m / GitHub per_page).
    // Clamped to >= 1 at load.
    int MaxUserChanges = 50;
    // Comma-separated "owner/repo" list the GitHub commit feed queries; empty disables it.
    std::string GitCommitRepos;
    // VCS feed layout: "unified" (merged newest-first) or "separate" (per-source
    // sections). Normalized to one of the two at load.
    std::string VcsFeedLayout = "unified";
    // Comma-joined PrefsSection ids the user collapsed in the Preferences window
    // (e.g. "tracker.backend,appearance.display"). Empty = all sections open.
    std::string PreferencesCollapsedSections;

    // --- Ticket-change monitor (docs/plans/ticket-change-monitor.md) ---
    // Periodically poll the backend for salient changes to the open panes' tracked
    // tickets and raise an in-app toast. On by default; opt-out here.
    bool TicketChangeMonitorEnabled = true;
    // Poll interval in seconds. Clamped to [30, 3600] at load (too-frequent polling
    // is wasteful; too-rare defeats the "near-real-time" intent).
    int TicketChangeMonitorIntervalSec = 120;
};

struct ViewSortSpec {
    std::string ColumnKey; // "id" or "field:status" etc.
    int Direction = 0;     // 0=None, 1=Ascending, 2=Descending (ImGuiSortDirection)
    bool operator==(const ViewSortSpec& o) const { return ColumnKey == o.ColumnKey && Direction == o.Direction; }
    bool operator!=(const ViewSortSpec& o) const { return !(*this == o); }
};

/// One ordered grid column: canonical key ("id" or "field:<id>") + width in pixels. Declared
/// here (rather than only in ViewColumnsPure.h) so ViewDefinition can hold it directly without
/// every TU that touches ViewDefinition pulling the pure-helpers header. See ViewColumnsPure.h
/// for the normalize / migrate / compare helpers built on top of this shape.
struct ViewColumn {
    std::string Key;
    float Width = 0.0f;

    bool operator==(const ViewColumn& o) const { return Key == o.Key && Width == o.Width; }
    bool operator!=(const ViewColumn& o) const { return !(*this == o); }
};

struct ViewDefinition {
    std::string Id;
    std::string Name;
    std::string Jql = "assignee=currentUser()";
    /// DERIVED ONLY — regenerated from Columns by NormalizeViewDefinition (ViewColumnsPure.h).
    /// Never assign this directly outside that function; it exists because the tracker sync
    /// layer (TrackerConfig::SelectedFields) and the CLI/MCP `fields` param want a bare id
    /// list. The visible column set, its order and its widths are Columns — the sole source
    /// of truth (column-view-save-simplification: Fields used to be a second, independently
    /// mutable copy of "which columns", and the two drifting is what reshuffled the grid on
    /// every Save).
    std::vector<std::string> Fields;
    /// The ordered column list: what exists, in what order, and how wide. Always complete and
    /// "id"-inclusive after NormalizeViewDefinition — never construct one by hand without
    /// normalizing it first.
    std::vector<ViewColumn> Columns;
    std::vector<ViewSortSpec> SortSpecs;
    /// Parent-issue hierarchy (per-view, persisted as `hide_parents` / `story_group_sort`).
    /// HideParents: drop rows that are a present parent of another row (leaf tasks/bugs only); also
    /// skips the sync-side missing-parent top-up. StoryGroupSort: after the column sort, re-nest each
    /// child directly under its present parent and indent by depth.
    bool HideParents = false;
    bool StoryGroupSort = false;

    bool operator==(const ViewDefinition& o) const {
        return Id == o.Id && Name == o.Name && Jql == o.Jql && Fields == o.Fields && Columns == o.Columns &&
               SortSpecs == o.SortSpecs && HideParents == o.HideParents && StoryGroupSort == o.StoryGroupSort;
    }
    bool operator!=(const ViewDefinition& o) const { return !(*this == o); }
};

struct ViewsStore {
    int Version = 1;
    std::string ActiveViewId;
    std::vector<ViewDefinition> Views;
};

/** One tracker backend's saved views (disk v2 `backends` entry). */
struct ViewWorkspaceState {
    std::string ActiveViewId;
    std::vector<ViewDefinition> Views;
    // Per-tracker toolbar buttons, appended after the global ToolbarConfig at render time.
    std::vector<ToolbarButton> ToolbarAppend;
};

namespace smatchet {
class SavedViewsSession;
}

/** Full smatchet_views.json on disk (version 2 with per-backend buckets). */
struct PersistentViewsFile {
    // As TrackerConfig::FromUnreadableFile: the file exists but could not be read, so this is empty or holds defaults,
    // and no save writes it over the file (#2898). Never persisted.
    bool FromUnreadableFile = false;
    int Version = 2;
    std::unordered_map<std::string, ViewWorkspaceState> Backends;
    /// Set in the views a session owns: its save then keeps what another instance stored meanwhile. Without it the
    /// views are written as they are. Neither this nor Defaults is persisted.
    std::shared_ptr<smatchet::SavedViewsSession> Session;
    /// The default views the session made for a backend that had none, as they were made.
    std::unordered_map<std::string, ViewWorkspaceState> Defaults;
};

/** One grid pane's persisted identity (multi-grid-tabs Slice 2, ADR-0018). The UI
 *  runtime half of a pane lives in GridPane (Source/Core/include/GridPane.h);
 *  only identity is durable. Dock geometry rides ImGui's .ini, not this file. */
struct GridPaneDescriptor {
    std::string Id;
    std::string Title;
    std::string BackendKey; ///< NormalizeViewsBackendKey output (forward-compat to <type>:<profileId>).
    std::string ViewId;     ///< Saved-view id inside that backend's views bucket.
};

/** Full smatchet_panes.json on disk: ordered pane list + the focused pane id. */
struct PersistentPanesFile {
    bool FromUnreadableFile = false; ///< As PersistentViewsFile::FromUnreadableFile; SavePanesToDisk refuses it.
    int Version = 1;
    std::vector<GridPaneDescriptor> Panes;
    std::string FocusedPaneId;
};

// Note: the previous public `SmatchetViewsDiskDetail::*` namespace (Parse / Serialize / default
// view helpers) was moved into the anonymous namespace of ConfigManager.cpp. They had exactly one
// caller (ConfigManager.cpp itself); leaving them inline in the header forced every consumer to
// re-parse ~140 LOC of nlohmann::json template-using code for no benefit.

struct PathRemapRule {
    std::string FromPrefix;
    std::string ToPrefix;
};

/** RGBA for Annotate Analysis UI status / find / tooltip widgets (ImGui); each array is {r,g,b,a} in 0..1.
 *  C++ syntax colors live on the active theme — see SmatchetTheme::GetSyntaxColors(). */
struct AnnotateUiThemeColors {
    float StatusInfo[4] = {0.55f, 0.92f, 0.75f, 1.0f};
    float StatusError[4] = {1.0f, 0.55f, 0.35f, 1.0f};
    float StatusWarning[4] = {1.0f, 0.85f, 0.2f, 1.0f};
    float FindHighlight[4] = {0.25f, 0.35f, 0.55f, 0.55f};
    float TextDisabled[4] = {0.55f, 0.55f, 0.58f, 1.0f};
    float ImportExisting[4] = {0.65f, 0.82f, 1.0f, 1.0f};
    float ClTooltipTitle[4] = {0.35f, 1.0f, 0.45f, 1.0f};
};

/** Settings for the Annotate Analysis tool (stored under `annotate_analysis` in smatchet_config.json). */
struct AnnotateAnalysisConfig {
    // As TrackerConfig::FromUnreadableFile: these are defaults, and SaveAnnotateAnalysis refuses them. Never persisted.
    bool FromUnreadableFile = false;

    /**
     * Runner seam for `p4` invocations (slice 3 of autonomous-debugging-no-creds).
     * Tests install a `tests/support/FakeP4Runner.h` lambda to drive
     * `P4Annotate.cpp:P4RunCommand` end-to-end without spawning the real binary.
     * Empty (default) → real `SubprocessCapture::Run` path; production behaviour
     * preserved.
     */
    using P4RunCommandFn = std::function<bool(const std::vector<std::string>& args, int& outExitCode,
                                              std::string& outStdout, std::string& outStderr)>;
    P4RunCommandFn P4RunOverride;
    std::string P4Executable = "p4";
    std::string P4VcExecutable = "p4vc";
    /** If non-empty, used instead of the default p4vc call, e.g. `p4vc timelapse -l {line} "{file}"`. Placeholders:
     *  {file}, {line}, {cl}. */
    std::string TimelapseCommandTemplate;
    /** If non-empty, used instead of default `p4vc change {cl}`. Placeholders: {cl}, {file}, {line}. */
    std::string ChangeCommandTemplate;
    /** Opened after "Ask AI" copies context to the clipboard. */
    std::string AiChatUrl;
    int DefaultMaxFrames = 64;
    std::vector<std::string> DefaultIgnoreKeywords;
    std::vector<PathRemapRule> PathRemaps;
    int ChangelistCacheMaxEntries = 512;
    /** Persisted state of the Annotate callstack raw/table view toggle; re-seeded on each window open. */
    bool ShowRawCallstack = false;
    AnnotateUiThemeColors UiColors{};
    /** Jira field id (e.g. customfield_10001) whose value populates the annotate callstack text. */
    std::string CallstackTrackerFieldId;
    /** Jira field id whose value (decimal CL) pre-fills "Before changelist" when annotate opens on an issue. */
    std::string LastFoundClTrackerFieldId;
    /** Jira field id (date) pre-filling the "or day" picker when annotate opens on an issue; empty if unset or blank.
     */
    std::string LastOccurrencesTrackerFieldId;
};

class ConfigManager {
  public:
    // Bump when the default dock layout changes incompatibly. On the first launch after an
    // upgrade the migration (LayoutSchemaVersion < this -> WriteDefaultImGuiSettingsFile, then
    // persist the new version, so it runs exactly once) must run in EVERY boot path that sets
    // io.IniFilename, before that assignment and before the first ImGui::NewFrame():
    // BootSetupImGui (Source/Standalone/main.cpp), SetupImGuiContext
    // (Source/Standalone/StandaloneAppBootstrap.cpp), InitImGuiFirstTime
    // (Source/Mobile/Android/android_main.cpp) and SmatchetImGuiHost::Initialize via
    // initImGuiContextAndBackend (Source/Core/src/Ui/SmatchetImGuiHost.cpp). A new boot path
    // copies the same block; a path without it ships the stale layout.
    // SmatchetUI::drawInitConfigOnce keeps only a post-first-frame fallback reset. Docking
    // rules: Source/Core/src/Ui/AGENTS.md § Docking.
    // Bumped to 2: schema-1 imgui.ini was corrupted by the old prepareTopLevelWindow bug
    // (SetNextWindowPos kicked panels out of dock nodes). Forces a one-shot reset so the
    // fixed layout + SetNextWindowDockID fallbacks pick up correctly.
    // Bumped to 3: rewrote default dock ini to a clean VS-shell tree (top split with
    // central + primary side bar + reserved secondary, bottom panel hosting Log/Audit/etc.).
    // Schema 2 is the milestone version. Boot path: Load cfg, compare schema,
    // if cfg.LayoutSchemaVersion < this, WriteDefault + persist, then ImGui auto-loads
    // the fresh ini via io.IniFilename. Pre-first-frame migration (matters because
    // runtime LoadIniSettingsFromDisk does NOT re-parent already-created windows).
    // Schema 3: Performance window DockId changed from 0x7 (invalid Split=X parent node)
    // to 0xA,7 (bottom-panel tab). Node 0x7 is a container, not a leaf — ImGui floats
    // any window docked into a parent node.
    // Bumped to 4: Annotate is now an embedded tab inside Smatchet - Active Project (no
    // longer a separate docked window). Removed dock nodes 0x7 (intermediate X-split) and
    // 0x3 (former 250px right pane for Annotate/Source Annotate). Node 0x2 (Active Project)
    // is now a direct child of 0x1 alongside 0x8 (Views), giving the grid more width.
    // Bumped to 5: added NoTabBar=1 to central node 0x2 so the dock-node tab header
    // ("Smatchet - Active Project") is suppressed — the in-window Grid / Annotate
    // tab bar is the only chrome the user sees on the active project panel.
    // Bumped to 6: AI assistant side-panel feature shipped (Phases A-E of
    // docs/plans/shipped/ai-assistant-side-panel.md). One-shot reset surfaces the new
    // right-anchored AI panel in the default VS-shell layout; the previous v5
    // ini stays valid (no panel in the dock tree means no migration error),
    // the bump just guarantees the new dock ID picks up cleanly on first launch
    // after the feature lands. All Ai* TrackerConfig fields default-load via
    // `j.value(..., default)` so v4 / v5 configs continue to load unchanged.
    // Bumped to 7: drag-and-snap — removed NoUndocking, cached ini needs reset.
    // Bumped to 10: freely dockable windows — NoTabBar→HiddenTabBar on central
    // node, Annotate promoted from embedded grid tab to standalone window.
    static const int kCurrentLayoutSchemaVersion = 10;

    struct CliOverrides {
        bool HasDbPath;
        std::string DbPath;
        bool HasBackendType;
        std::string BackendType;
        bool HasMcpPort;
        int McpPort;
        bool HasMcpAllowRemote;
        bool McpAllowRemote;
        // --vsync / --no-vsync launch override (not persisted; seeds the
        // smatchet::vsync hub at boot, below env, above persisted config).
        bool HasVsync;
        bool Vsync;

        CliOverrides()
            : HasDbPath(false), DbPath(), HasBackendType(false), BackendType(), HasMcpPort(false), McpPort(0),
              HasMcpAllowRemote(false), McpAllowRemote(false), HasVsync(false), Vsync(true) {}
    };

    // Legacy compatibility entrypoint: use the same base for both runtime assets and writable files.
    static void SetBaseDirectoryForFiles(const std::string& baseDir);
    static void SetRuntimeAssetDirectory(const std::string& baseDir);
    static void SetUserDataDirectory(const std::string& baseDir);

    /** Directory used for writable config/views/cache files (trailing separator if set). Empty if unset.
     *  Returned BY VALUE (a snapshot taken under an internal mutex) — these globals can be reassigned at
     *  runtime via Set*Directory while a background thread reads them, so handing back a reference would
     *  race. Bind to `const std::string&` (lifetime-extended) or copy; do not store the address. */
    static std::string GetFilesBaseDirectory();
    static std::string GetRuntimeAssetDirectory();
    static std::string GetUserDataDirectory();
    static std::string GetDefaultSettingsPath();

    /** Where writable files (config / views / SQLite cache / imgui.ini) live.
     *   - `Portable`  → next to the runtime assets (exe dir for standalone,
     *                   `<UnrealProject>/Saved/` for the plugin).
     *   - `Shared`    → OS user-data dir (`%LOCALAPPDATA%\Smatchet` on Windows,
     *                   `~/Library/Application Support/Smatchet` on macOS,
     *                   `$XDG_CONFIG_HOME/Smatchet` on Linux). */
    enum class StoragePreference { Portable, Shared };

    /** Persisted marker file storing the user's explicit choice. Lives alongside the
     *  runtime assets so it survives reinstalls of the OS-level user data. Absent file
     *  means "no explicit choice — caller's default applies" — standalone defaults to
     *  `Shared`, Unreal plugin defaults to `Portable` (preserves legacy per-project storage). */
    static std::string GetStoragePreferenceFlagPath(const std::string& runtimeAssetDir);

    /** Read explicit user preference from the marker file. When absent or malformed,
     *  return `defaultIfMissing`. Cheap (one stat + one short read). */
    static StoragePreference GetStoragePreference(const std::string& runtimeAssetDir,
                                                  StoragePreference defaultIfMissing);

    /** Write the explicit preference. Takes effect on next launch — paths are resolved
     *  at startup. `VoidOk()` on success; `VoidResult::Err(msg)` on a write failure. */
    static VoidResult SetStoragePreference(const std::string& runtimeAssetDir, StoragePreference pref);

    /** Platform-resolved shared user-data directory (trailing separator). Empty when the
     *  OS doesn't expose the expected env vars (degraded — caller should fall back to
     *  the runtime asset dir). Cross-platform: %LOCALAPPDATA% \ macOS Library \ XDG. */
    static std::string GetPlatformSharedUserDataDirectory();

    /** Host-injected override for the platform shared user-data dir. A host that knows a
     *  path Core cannot compute itself (e.g. Android's app-private dir, resolved via JNI in
     *  the host and unavailable to Core's <android/...>-free translation units) calls this
     *  before bootstrap; GetPlatformSharedUserDataDirectory() then returns it verbatim,
     *  letting the mobile host reuse the desktop config bootstrap with no #ifdef branch.
     *  Empty string clears the override (resume OS resolution). Stored normalized. */
    static void SetPlatformSharedUserDataDirectoryOverride(const std::string& dir);

    /** Mobile-host hook for Android secret-at-rest (audit H2). Installs the Keystore-backed
     *  protect / unprotect providers Core uses to encrypt config secrets (API keys, tokens) at rest
     *  on Android, replacing the loud plaintext fallback. `protector` maps a plaintext secret to an
     *  opaque storage token (base64 Keystore ciphertext); `unprotector` reverses it. BOTH MUST be
     *  fail-safe — return an EMPTY string on ANY Keystore/JNI failure so Core never persists or
     *  surfaces a secret in cleartext. Call ONCE from the mobile host at boot, BEFORE the first
     *  ConfigManager::Load(); the providers are consulted on the config Save/Load paths. Passing
     *  empty std::functions clears them (Core reverts to the plaintext passthrough + warning). Inert
     *  on desktop builds — the Windows DPAPI and POSIX 0600 paths never consult these. */
    static void SetAndroidSecretProvider(std::function<std::string(const std::string&)> protector,
                                         std::function<std::string(const std::string&)> unprotector);

    static nlohmann::json LoadJsonFile(const std::string& path);

    /// Why defaults are silently in use although the user config file exists. `FileName` is empty when they are not.
    struct StartupConfigWarning {
        std::string FileName;
        bool Unreadable = false; ///< True: it could not be read, and this session saves nothing over it (#2646).
                                 ///< False: its content is damaged; the next save replaces it and keeps a copy.
    };
    /// One-shot startup notice for the session's `live` config. The UI takes it once at startup and raises a toast;
    /// the damaged-file latch clears on read. "Unreadable" is decided by `live` alone: a read that failed for
    /// another caller, after or before the live config loaded well, put no defaults in use.
    static StartupConfigWarning TakeStartupConfigWarning(const TrackerConfig& live);
    /// The next warning about smatchet_views.json or smatchet_panes.json (#2898); false when there is none. Cheap when
    /// there is none, so the UI polls it every frame. A damaged file is reported by the load that finds it.
    static bool TakeLayoutFileWarning(StartupConfigWarning& out);
    /// Report that the session runs on defaults because the layout file `path` could not be read. For the code that
    /// holds the session's views or panes: a read that failed for another caller put no lasting defaults in use.
    static void NoteUnreadableLayoutFile(const std::string& path);
    /// The user config over the default-settings layer. `outUnreadable`, when given, tells whether the user config
    /// exists but could not be read, so what is returned says nothing about the user's settings.
    static nlohmann::json LoadMergedConfigJson(bool* outUnreadable = nullptr);
    static std::string NormalizeUiLanguageCode(const std::string& code);
    /// Atomically replace the config file with `j`. Returns false when the write failed (the file on
    /// disk is left as it was); a failure is logged and raises the one-per-episode notice that
    /// `TakeConfigWriteFailureNotice` hands to the UI (#2641).
    static bool WriteConfigJson(const nlohmann::json& j);
    /// Read-modify-write of individual keys in the raw config JSON, under the config write lock:
    /// flush any queued worker snapshot, re-read the merged JSON, apply `mutate`, write it back and
    /// invalidate the Load() cache. Use this instead of LoadMergedConfigJson + WriteConfigJson, which
    /// is unsequenced against the other writers and can revert a snapshot that lands in between.
    /// Returns false when this call's own write failed (#2641).
    static bool UpdateConfigJson(const std::function<void(nlohmann::json&)>& mutate);
    /// Add an identified Linear key to the settings (TrackerConfig::LinearAccounts), in place of an older entry of the
    /// same key. Later loads give it even when the write failed; then it is written with the next one, and this returns
    /// false. Blocking: never call it on the UI thread.
    static bool RememberLinearAccount(const smatchet::linear_account::LinearAccount& account);
    /// Linear works with this key but does not name its account: drop the entry an older version's settings gave it, so
    /// that the key gets a cache key of its own and its writes can be sent. An identified entry stays. Blocking.
    static void ForgetUnnamedLinearKey(const std::string& keyHash, const std::string& host);
    /// UI thread, every frame: give the live config the accounts identified since the start. No file access. Returns
    /// true when that changed `live`.
    static bool AdoptLinearAccounts(TrackerConfig& live);
    /// When a key written by `SetConfigKey` takes effect in the running application.
    enum class KeyEffect {
        Live,     ///< The caller also updates the UI's live config, through `ApplyKeyWrite`.
        FileOnly, ///< The UI sets its own value of the key; only the file, and what loads it, changes. A whole-config
                  ///< save keeps the written value until another `SetConfigKey` of the key.
        Restart,  ///< The live config and this process's `Load` keep the old value until the process restarts.
    };
    enum class KeyApply {
        Applied,
        Superseded, ///< A newer write or a newer choice replaced this one; nothing changed.
        Busy,
    };
    /// One `SetConfigKey` write.
    struct KeyWrite {
        std::string JsonKey;
        std::uint64_t Number = 0; ///< Later writes of a key have higher numbers.
        TrackerConfig Image;      ///< What a fresh `Load` gives after the write (clamps and env overrides applied).
    };
    /// Write one key of the plain string / bool / int tables to the file, under the config write lock. The UI's live
    /// config does not know of it yet and is saved whole, so a later `Save` whose image still carries the live
    /// config's old value writes `value` instead: until `ApplyKeyWrite` for `KeyEffect::Live`, until the restart for
    /// the others. A `Save` with any other value is a newer choice (made in Preferences, or a pane switch
    /// for the tracker type) and wins. Returns false, leaving `outWrite` alone, when the file could not be written.
    static bool SetConfigKey(const std::string& jsonKey, const nlohmann::json& value, KeyEffect effect,
                             KeyWrite* outWrite = nullptr);
    /// What the next start loads: `Load` without the running values of `KeyEffect::Restart` keys. Environment
    /// overrides and clamps apply. Never waits for the config write lock.
    static TrackerConfig LoadSaved();
    /// Grows whenever the settings `Load` gives may have changed. Work that waits for a setting looks again when this
    /// differs from the value read before its last look. Any thread; no file access.
    static std::uint64_t ChangeCount();
    /// UI thread. Give `live` the value of a `KeyEffect::Live` write, and let its later saves carry whatever value
    /// `live` then has. Pass null when the live config is not loaded yet: its first load reads the file. Never waits
    /// for another thread's config write: on `Busy` nothing changed, try again in a later frame.
    static KeyApply ApplyKeyWrite(const KeyWrite& write, TrackerConfig* live);
    /// UI thread, never waits. The user edited these keys in Preferences to the values `live` holds: the next whole
    /// save of the live config that reaches the file writes them and drops a value a command wrote for them before.
    /// Until then `Load` is unchanged, so a choice is never seen apart from the rest of its save (new credentials for
    /// a new site). A later `SetConfigKey` of a key replaces its choice. For the `KeyEffect::Restart` keys, which the
    /// live config holds at their running value until a restart: what Preferences shows is what the user chose.
    static void ChooseConfigKeys(const TrackerConfig& live, const std::vector<std::string>& jsonKeys);
    /// The settings file as it is now, for `config.reload`.
    struct FileReload {
        TrackerConfig Running;            ///< What `Load` gives.
        TrackerConfig Image;              ///< What the next start loads.
        std::uint64_t ReadAt = 0;         ///< `ChangeCount` before the read.
        std::vector<std::string> Changed; ///< The keys the running window has another value of. One that already waits
                                          ///< for a restart (`SetConfigKey`) is left out.
    };
    /// Blocking. False when the file is missing, damaged or unreadable: its settings are unknown then, not defaults.
    static bool ReadForReload(FileReload& out);
    /// True for a key that says where, or as whom, this process talks to a tracker, or that is a secret. The running
    /// process must not take only part of such a change.
    static bool IsConnectionKey(const std::string& jsonKey);
    /// Let `Load` give the value `reload` read for each of `keys`, and for no other key. May wait for a save in
    /// progress. False when the settings changed since that read: read again. The next save lets `Load` give the whole
    /// file again.
    static bool PublishReload(FileReload& reload, const std::vector<std::string>& keys);
    /// UI thread. Give `live`, and a save of it that is still queued, the file's value of each of `keys` (plain string
    /// / bool / int tables) that `isAllowed` accepts. Left alone: a key with a change that is not saved yet, one the
    /// environment or the command line sets, one with a command's write still to come, and one that got another value
    /// in the file since the read. `applied` gets the keys that changed. Never waits. `Busy`: nothing changed, try
    /// again in a later frame.
    static KeyApply ApplyReload(const FileReload& reload, const std::vector<std::string>& keys,
                                const std::function<bool(const std::string&, const nlohmann::json&)>& isAllowed,
                                TrackerConfig& live, std::vector<std::string>& applied);
    /// The value behind `jsonKey` (plain string / bool / int tables); null for a key that is in none of them.
    static nlohmann::json ConfigKeyValue(const std::string& jsonKey, const TrackerConfig& config);
    /// Copy the one field behind `jsonKey` (plain string / bool / int tables) from `from` to `to`. Returns true when
    /// that changed `to`.
    static bool CopyConfigKey(const std::string& jsonKey, const TrackerConfig& from, TrackerConfig& to);

    /// True once per failure episode: the first config write that fails after a successful one (or
    /// since start) raises it, and taking it lowers it. Lock-free; safe to poll from the UI thread
    /// every frame. The UI turns it into a visible cue, so a failed save is never log-only (#2641).
    static bool TakeConfigWriteFailureNotice();

    /// Invalidate the in-process Load() cache so the next call re-reads from disk.
    /// Call after WriteConfigJson() to ensure the change is visible without restarting.
    static void InvalidateCache();

    /// Whole-image write of `config` over the on-disk tracker keys. Serialized against the other
    /// locked config writers (Update, UpdateConfigJson, SaveAnnotateAnalysis, the config-save worker),
    /// and — since #2191 — correctly SEQUENCED against the coalescing config-save worker: a snapshot still queued when
    /// this is called is written FIRST, inside the same critical section, so it can never land afterwards and revert
    /// this write. Correct only for a caller whose `config` derives from the same live object the worker's snapshots do
    /// (the UI's `d.cfg`). A caller that builds its image from a fresh `Load()` must use `Update()` instead, or it will
    /// clobber concurrent edits it never read. The Lua consent fields (ApprovedLuaScripts,
    /// LuaScriptConsentInitialized, LuaScriptConsentEnforced) are kept as the file has them, when it has any: only
    /// `Update()` (or `UpdateConfigJson()`) changes them, so a stale image cannot undo a revoke.
    /// A setting that still has the value the environment or the command line gave it keeps the file's value, and a
    /// stored key that could not be decrypted stays (TrackerConfig::Overrides, UnreadableSecrets).
    /// Writes nothing, and raises the write-failure notice, when the config file exists but cannot be read, or when
    /// `config` was loaded while it could not (TrackerConfig::FromUnreadableFile).
    static void Save(const TrackerConfig& config);

    /// Read-modify-write the persisted `TrackerConfig` under the config write lock: flush any
    /// queued worker snapshot, re-read from disk, apply `mutate`, write the result back. `mutate` gets, and
    /// this returns, the file's values: no environment or command-line override is in them (one exception: the
    /// returned image, when a queued snapshot could not be written first). Returns the image that was written. This is
    /// the seam for every writer that does NOT own the live config object — it reads inside the critical section, so it
    /// cannot revert an edit made between its read and its write, which the `Load()`-modify-`Save()` shape it replaces
    /// could
    /// (#2191). `mutate` runs with the write lock held: keep it to plain field assignment, and
    /// never call back into `ConfigManager` from it: a write there throws std::logic_error. An empty `mutate` writes
    /// nothing and just returns the current config. `mutate` may run TWICE, on two images: when a
    /// queued snapshot could not be written, it is also applied to that snapshot before it goes back to
    /// the config-save worker (#2641), so it must be a pure function of its argument. When this
    /// call's own write fails, the mutated image goes to the worker to retry. The Lua consent fields
    /// are the exception: a failed change to them is dropped, from the retry and from the returned
    /// image, so a caller changing them must check `outStored`. A failed
    /// LuaScriptConsentInitialized is still stored by the next write that holds the consent keys, so the next
    /// launch does not approve every script present. With a failed queued snapshot, the returned
    /// image is that snapshot with `mutate` applied (what will be written).
    /// When another instance does not release the file in time, nothing is written and `outStored` is false; the change
    /// then lives on only in a queued snapshot, if there is one.
    /// `outStored`, when given, is set to whether this call's own write reached the disk. A caller
    /// that must know a change is saved uses it: the returned image does not say.
    /// False also when `mutate` is empty or throws.
    static TrackerConfig Update(const std::function<void(TrackerConfig&)>& mutate, bool* outStored = nullptr);

    /// Write the config-save worker's queued `TrackerConfig` snapshot, if any, right now. Used by
    /// the worker's own drain — the snapshot may only ever be written from inside the write lock,
    /// which is what keeps it ordered against synchronous saves (#2191).
    static void FlushPendingTrackerSave();
    static AnnotateAnalysisConfig LoadAnnotateAnalysis();
    /// Read-modify-write of the `annotate_analysis` block. False when the write did not reach the disk
    /// (logged, and raised through TakeConfigWriteFailureNotice), or `b` holds defaults because the config
    /// could not be read when it was loaded: that image is never written, so do not retry it.
    static bool SaveAnnotateAnalysis(const AnnotateAnalysisConfig& b);

    static TrackerConfig Load(const CliOverrides& cli = CliOverrides());

    static std::string GetConfigPath();
    static std::string GetViewsPath();
    static std::string GetImGuiSettingsPath();
    /// Sibling of GetImGuiSettingsPath() for the mobile content-dockspace layout
    /// (imgui_mobile.ini). Kept separate so the desktop imgui.ini is never touched
    /// in mobile mode (the shell intercepts WantSaveIniSettings → this path).
    static std::string GetMobileImGuiSettingsPath();
    /// Repair a corrupt/hand-edited mobile-nav config in place: drop unknown page
    /// ids, dedup (keep first), empty→full default, force MobileHomePage known +
    /// present in the list, guarantee >=1 visible page. Called on load + after the
    /// Preferences Mobile-group edits. Pure logic — unit-tested (Bucket A).
    static void SanitizeMobileNav(TrackerConfig& cfg);
    /// True when `jsonKey` is a plain integer setting (read through the int field table on load). config.set
    /// uses it to reject a value that is not an integer, instead of writing a string the load would trip over.
    static bool IsIntConfigKey(const std::string& jsonKey);
    /// True when `jsonKey` is a plain boolean / string setting (read through the bool / string field tables). Like
    /// IsIntConfigKey: config.set refuses a value of another type instead of writing one the load cannot take.
    static bool IsBoolConfigKey(const std::string& jsonKey);
    static bool IsStringConfigKey(const std::string& jsonKey);
    /// Reads a JSON number as an int: an integer must fit an int; a float is accepted only when it is integral and
    /// in range (a hand-edited `60.0` works, `3.5` is refused). False leaves `out` untouched. The one range rule
    /// shared by the config load and config.set.
    static bool JsonToInt(const nlohmann::json& v, int& out);

    static const char* GetDefaultImGuiDockLayoutIni();
    /// The default layout with the panel and the primary side bar on the sides `cfg` asks for (PanelDockSide,
    /// PrimarySideBarOnRight). The dock node ids are the same in every arrangement; the default sides give
    /// GetDefaultImGuiDockLayoutIni() itself.
    static std::string DefaultImGuiDockLayoutIniFor(const TrackerConfig& cfg);
    static bool WriteDefaultImGuiSettingsFile(const TrackerConfig& cfg);
    static void EnsureDefaultImGuiSettingsFile(const TrackerConfig& cfg);
    /// Loads the config and makes GetImGuiSettingsPath() ready for ImGui: the default layout is written when the file
    /// is missing or from an older kCurrentLayoutSchemaVersion. Every boot path calls it before it sets io.IniFilename.
    static void PrepareImGuiSettingsForBoot();

    /** Normalize config tracker string to a stable backend bucket key (`Jira` or `Plane`). */
    static std::string NormalizeViewsBackendKey(const std::string& trackerType);

    /** Closed set of known backend keys (Jira, Plane, GitHub). Single source for picker + command enum. */
    static const std::vector<std::string>& KnownBackendKeys();

    /** True iff the minimum credentials for `backendKey` are non-empty in `cfg`. */
    static bool BackendCredentialsPresent(const TrackerConfig& cfg, const std::string& backendKey);

    /// Only to look at the views. What is changed in the result cannot be saved: use UpdatePersistentViews.
    static PersistentViewsFile LoadPersistentViewsFromDisk();
    enum class ViewsUpdate {
        Stored,
        Unchanged, ///< `change` returned false; nothing was written.
        Failed,    ///< Nothing was written; logged, and raised through TakeConfigWriteFailureNotice.
    };
    /// The one way to write smatchet_views.json: loads it, applies `change` and writes it back, with other threads and
    /// other instances kept out in between (#3076). `change` returns whether there is something to write, and is not
    /// called for a file that cannot be read, which is kept as it is. Fails too when another instance does not release
    /// the file in time. A damaged file is copied beside itself first. Blocking; not from inside `change`.
    static ViewsUpdate UpdatePersistentViews(const std::function<bool(PersistentViewsFile&)>& change);
    static void EnsureViewBucketBootstrapped(PersistentViewsFile& disk, const std::string& backendKey,
                                             const TrackerConfig& cfg, bool& outDirty);
    static ViewsStore ViewWorkspaceToViewsStore(const ViewWorkspaceState& ws);
    static void ViewsStoreToViewWorkspace(const ViewsStore& slice, ViewWorkspaceState& ws);

    /** The active backend's views: those of the running UI, else from the file, with a default view if it has none. */
    static ViewsStore LoadViewsOrBootstrap(const TrackerConfig& cfg);

    /** The view whose Id equals `activeViewId`, else the first view, else nullptr (empty bucket).
     *  Shared resolver for both `ViewsStore` and `ViewWorkspaceState` (same Views/ActiveViewId shape). */
    static const ViewDefinition* FindActiveViewOrFirst(const std::vector<ViewDefinition>& views,
                                                       const std::string& activeViewId);

    // --- Grid panes (smatchet_panes.json — multi-grid-tabs Slice 2, ADR-0018) ---
    static std::string GetPanesPath();
    static PersistentPanesFile LoadPanesFromDisk();
    /// Whole-file write of smatchet_panes.json, with the rules of UpdatePersistentViews. A refused `disk` that is
    /// itself FromUnreadableFile raises no notice: the pane layout is saved without the user asking for it.
    static bool SavePanesToDisk(const PersistentPanesFile& disk);
    /** Load smatchet_panes.json; when empty/absent, default-bootstrap exactly ONE pane
     *  from cfg.TrackerType + that backend's active view (zero-migration for existing
     *  single-grid installs). Writes nothing, so the UI thread may call it: `outBootstrapped` tells the caller to save
     *  the new pane (config_save::EnqueuePersistentPanes). It is false when the panes or the views file
     *  could not be read. Never returns an empty pane list. */
    static PersistentPanesFile LoadPanesOrBootstrap(const TrackerConfig& cfg, bool* outBootstrapped = nullptr);

    // Crash-safe write: stages the bytes in a unique exclusive sibling (<path>.part-<pid>-<n>, owner-only,
    // fsync'ed) via fileio::WriteFileAtomically, then atomically renames it onto <path>. Used by
    // FieldCatalogCache as well as the internal Write* helpers, so it stays in the public API.
    static bool AtomicWriteTextFile(const std::string& path, const std::string& content);
};

#endif
