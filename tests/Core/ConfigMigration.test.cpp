// ConfigMigration tests — exercise the schema-evolution paths in ConfigManager:
// fixture round-trip, idempotent re-migrate, hostile inputs (truncated /
// garbage / unknown-version).
//
// Smatchet's on-disk `smatchet_config.json` does NOT carry an explicit schema
// version field for the broad config — evolution is by-default-value (a new
// field on `TrackerConfig` reads as its default until the user saves once).
// Two explicit version-like markers exist:
//   1. `layout_schema_version` (int) — bumped per `kCurrentLayoutSchemaVersion`
//      when the embedded ImGui dock layout changes incompatibly.
//   2. `migrated_inherit_issuetype_v1` (bool) — one-shot migration flag that
//      injects "issuetype" into both new-issue inherit lists when absent.
//
// Pillar 3 (never crash) is the load-bearing invariant under [high-risk]: every
// hostile fixture must terminate `ConfigManager::Load()` cleanly with sensible
// defaults plus a `LOG_ERROR` (caller can observe via Logger), never abort.

#include "../support/TestEnvGuard.h"

#include "ConfigManager.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace {

// Read a fixture file under tests/fixtures/config/ relative to the test exe's
// expected working directory. CTest runs from build/<preset>/, so we walk up
// to the source tree to find tests/fixtures/. As a fallback we also try
// SMATCHET_TEST_FIXTURES env var.
std::string ReadFixture(const std::string& name) {
    // Candidate locations to probe, in order. CTest under our presets runs
    // SmatchetTests.exe from build/ninja-test-msys2/tests/, but we may also be
    // launched directly via the script-runner or from the source root.
    const char* envOverride = std::getenv("SMATCHET_TEST_FIXTURES");
    const std::string candidates[] = {
        envOverride ? (std::string(envOverride) + "/" + name) : std::string(),
        "tests/fixtures/config/" + name,
        "../../tests/fixtures/config/" + name,
        "../../../tests/fixtures/config/" + name,
        "../tests/fixtures/config/" + name,
    };
    for (const std::string& path : candidates) {
        if (path.empty())
            continue;
        std::ifstream f(path, std::ios::binary);
        if (f.good()) {
            std::ostringstream ss;
            ss << f.rdbuf();
            return ss.str();
        }
    }
    return std::string();
}

// Drop `contents` at <guarded dir>/smatchet_config.json and force the next Load
// to re-read from disk.
void WriteConfigRaw(const smatchet_tests::TestEnvGuard& env, const std::string& contents) {
    const std::string path = env.DirWithSep() + "smatchet_config.json";
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!contents.empty()) {
        f.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    }
    f.close();
    ConfigManager::InvalidateCache();
}

bool Contains(const std::vector<std::string>& v, const std::string& s) {
    return std::find(v.begin(), v.end(), s) != v.end();
}

} // namespace

TEST_CASE("ConfigMigration fixture v5 loads with stable schema shape") {
    smatchet_tests::TestEnvGuard env;
    const std::string raw = ReadFixture("v5.json");
    REQUIRE_FALSE(raw.empty()); // fixture must be present; else test infra is broken
    WriteConfigRaw(env, raw);

    const TrackerConfig cfg = ConfigManager::Load();

    // Schema-stable identity fields round-trip from the fixture.
    CHECK(cfg.TrackerType == "Jira");
    CHECK(cfg.ReadOnlyMode == false);
    // Avoid odr-use of the in-class static const int (no out-of-line definition); compare the
    // loaded value directly against the literal version baked into the fixture (v5).
    // After the v5 → v6 bump (AI assistant feature, Phase E), `kCurrentLayoutSchemaVersion`
    // moved past the fixture's frozen `5`. ConfigManager::Load() preserves the raw int
    // (no auto-upgrade — the runtime callers in SmatchetUI / Source/Standalone main detect
    // the < kCurrentLayoutSchemaVersion case and reset + bump there), so the fixture value
    // remains `5` after Load. The drift assertion now asserts the OLD-fixture invariant
    // rather than a stale "current == fixture" coincidence.
    CHECK(cfg.LayoutSchemaVersion == 5);
    CHECK(cfg.LayoutSchemaVersion < +ConfigManager::kCurrentLayoutSchemaVersion);
    // MigratedInheritIssueTypeV1 was true in the v5 fixture, so the one-shot inject is a no-op
    // and the persisted inherit list survives unchanged.
    CHECK(cfg.MigratedInheritIssueTypeV1 == true);
    CHECK_FALSE(cfg.NewIssueInheritFieldIds.empty());
    CHECK_FALSE(cfg.NewIssueInheritFieldIdsPlane.empty());
    // Sanity: the fixture's MCP port is reflected.
    CHECK(cfg.McpPort == 8765);
}

TEST_CASE("ConfigMigration fixture v4 (pre-issuetype-injection) bumps MigratedInheritIssueTypeV1 to true") {
    smatchet_tests::TestEnvGuard env;
    const std::string raw = ReadFixture("v4.json");
    REQUIRE_FALSE(raw.empty());
    WriteConfigRaw(env, raw);

    const TrackerConfig cfg = ConfigManager::Load();

    // After migration, the flag is set and "issuetype" was injected at the front of both lists.
    CHECK(cfg.MigratedInheritIssueTypeV1 == true);
    REQUIRE_FALSE(cfg.NewIssueInheritFieldIds.empty());
    REQUIRE_FALSE(cfg.NewIssueInheritFieldIdsPlane.empty());
    CHECK(cfg.NewIssueInheritFieldIds.front() == "issuetype");
    CHECK(cfg.NewIssueInheritFieldIdsPlane.front() == "issuetype");
    CHECK(Contains(cfg.NewIssueInheritFieldIds, "issuetype"));
    CHECK(Contains(cfg.NewIssueInheritFieldIdsPlane, "issuetype"));
}

TEST_CASE("ConfigMigration is idempotent on re-Load") {
    smatchet_tests::TestEnvGuard env;
    const std::string raw = ReadFixture("v5.json");
    REQUIRE_FALSE(raw.empty());
    WriteConfigRaw(env, raw);

    const TrackerConfig first = ConfigManager::Load();
    ConfigManager::InvalidateCache();
    const TrackerConfig second = ConfigManager::Load();
    ConfigManager::InvalidateCache();
    const TrackerConfig third = ConfigManager::Load();

    // Migration markers stable across repeated Load() calls.
    CHECK(first.MigratedInheritIssueTypeV1 == second.MigratedInheritIssueTypeV1);
    CHECK(second.MigratedInheritIssueTypeV1 == third.MigratedInheritIssueTypeV1);

    // Inherit lists are stable across reloads (no drift, no duplicate inject).
    CHECK(first.NewIssueInheritFieldIds == second.NewIssueInheritFieldIds);
    CHECK(second.NewIssueInheritFieldIds == third.NewIssueInheritFieldIds);
    CHECK(first.NewIssueInheritFieldIdsPlane == second.NewIssueInheritFieldIdsPlane);
    CHECK(second.NewIssueInheritFieldIdsPlane == third.NewIssueInheritFieldIdsPlane);

    // Top-level identity also stable.
    CHECK(first.TrackerType == second.TrackerType);
    CHECK(first.LayoutSchemaVersion == second.LayoutSchemaVersion);
}

TEST_CASE("ConfigMigration v4 -> v5 -> v5 reload preserves injected issuetype" * doctest::test_suite("[high-risk]")) {
    smatchet_tests::TestEnvGuard env;
    const std::string raw = ReadFixture("v4.json");
    REQUIRE_FALSE(raw.empty());
    WriteConfigRaw(env, raw);

    // First Load runs the one-shot inject, second Load (after persisting) sees the flag set
    // and skips the inject — the list shape persists.
    const TrackerConfig first = ConfigManager::Load();
    REQUIRE_FALSE(first.NewIssueInheritFieldIds.empty());
    CHECK(first.NewIssueInheritFieldIds.front() == "issuetype");
    const std::size_t firstSize = first.NewIssueInheritFieldIds.size();

    // Persist + reload — Save() writes migrated_inherit_issuetype_v1=true to disk so the
    // second Load() takes the fast path.
    ConfigManager::Save(first);
    ConfigManager::InvalidateCache();
    const TrackerConfig second = ConfigManager::Load();
    CHECK(second.MigratedInheritIssueTypeV1 == true);
    REQUIRE_FALSE(second.NewIssueInheritFieldIds.empty());
    CHECK(second.NewIssueInheritFieldIds.front() == "issuetype");
    // No duplicate inject — count is unchanged across reloads.
    CHECK(second.NewIssueInheritFieldIds.size() == firstSize);
}

TEST_CASE("ConfigMigration hostile input: garbage JSON falls back to defaults" * doctest::test_suite("[high-risk]")) {
    smatchet_tests::TestEnvGuard env;
    const std::string raw = ReadFixture("garbage.json");
    REQUIRE_FALSE(raw.empty());
    WriteConfigRaw(env, raw);

    // Pillar 3 (never crash): Load() must terminate cleanly and return a sensible default config
    // even when the on-disk file is not a JSON object.
    const TrackerConfig cfg = ConfigManager::Load();

    // Sensible default — empty domain / token / etc., default tracker type, default port.
    CHECK(cfg.Domain.empty());
    CHECK(cfg.Email.empty());
    CHECK(cfg.ApiToken.empty());
    CHECK_FALSE(cfg.McpPort == 0); // default applies (non-zero), see SmatchetDefaults
}

TEST_CASE("ConfigMigration hostile input: truncated JSON mid-key does not crash" * doctest::test_suite("[high-risk]")) {
    smatchet_tests::TestEnvGuard env;
    const std::string raw = ReadFixture("truncated.json");
    REQUIRE_FALSE(raw.empty());
    WriteConfigRaw(env, raw);

    // Truncated mid-key — parser throws, Load() catches, returns defaults.
    const TrackerConfig cfg = ConfigManager::Load();

    // Same default invariant — empty user secrets, struct defaults survive.
    CHECK(cfg.Domain.empty());
    CHECK(cfg.ApiToken.empty());
}

TEST_CASE("ConfigMigration hostile input: empty file does not crash" * doctest::test_suite("[high-risk]")) {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, std::string()); // zero bytes
    const TrackerConfig cfg = ConfigManager::Load();
    CHECK(cfg.Domain.empty());
    CHECK(cfg.ApiToken.empty());
}

TEST_CASE("ConfigMigration hostile input: unknown future-version layout falls back gracefully" *
          doctest::test_suite("[high-risk]")) {
    smatchet_tests::TestEnvGuard env;

    // Simulate a future config that bumped layout_schema_version far past kCurrentLayoutSchemaVersion.
    // ConfigManager treats this as "user has a newer schema we don't recognize" — load the raw int
    // and let the caller decide whether to force a re-write. The Load() path must not crash.
    const std::string future = "{\"layout_schema_version\":999,\"tracker_type\":\"Plane\"}";
    WriteConfigRaw(env, future);

    const TrackerConfig cfg = ConfigManager::Load();
    CHECK(cfg.LayoutSchemaVersion == 999);
    CHECK(cfg.TrackerType == "Plane");
}

TEST_CASE("ConfigMigration hostile input: negative layout_schema_version is clamped to 0") {
    smatchet_tests::TestEnvGuard env;
    const std::string negative = "{\"layout_schema_version\":-7}";
    WriteConfigRaw(env, negative);

    const TrackerConfig cfg = ConfigManager::Load();
    // ConfigManager::Load() clamps negative LayoutSchemaVersion to 0 (defensive).
    CHECK(cfg.LayoutSchemaVersion == 0);
}

TEST_CASE("ConfigMigration migrated_inherit_issuetype_v1 missing on disk: one-shot injection") {
    smatchet_tests::TestEnvGuard env;
    // Pre-migration shape: no `migrated_inherit_issuetype_v1` key, no inherit-list keys either.
    const std::string preMigration = "{\"tracker_type\":\"Jira\",\"read_only_mode\":false}";
    WriteConfigRaw(env, preMigration);

    const TrackerConfig cfg = ConfigManager::Load();

    // The one-shot migration ran and "issuetype" is at the front of both inherit lists.
    CHECK(cfg.MigratedInheritIssueTypeV1 == true);
    REQUIRE_FALSE(cfg.NewIssueInheritFieldIds.empty());
    REQUIRE_FALSE(cfg.NewIssueInheritFieldIdsPlane.empty());
    CHECK(cfg.NewIssueInheritFieldIds.front() == "issuetype");
    CHECK(cfg.NewIssueInheritFieldIdsPlane.front() == "issuetype");
}

// --- DeepSeek provider — additive config keys round-trip ---
//
// Mirrors the Anthropic save/load shape. The new keys are additive — older
// configs without them hydrate to the construct-time defaults via
// `j.value(..., default)`. Tests below assert the Save -> Load round-trip
// preserves the values and (on Win32) that a hand-edited legacy plaintext
// `ai_deepseek_api_key` field migrates to `ai_deepseek_api_key_enc` on
// the eager Save() at the bottom of Load().

TEST_CASE("ConfigMigration DeepSeek fields round-trip via Save -> Load") {
    smatchet_tests::TestEnvGuard env;

    TrackerConfig out;
    out.AiProviderKind = 4; // DeepSeek
    out.AiDeepSeekApiKey = "sk-deepseek-roundtrip";
    out.AiDeepSeekBaseUrl = "https://api.deepseek.example/v1";
    out.AiModelDeepSeek = "deepseek-reasoner";
    ConfigManager::Save(out);
    ConfigManager::InvalidateCache();

    const TrackerConfig back = ConfigManager::Load();
    CHECK(back.AiProviderKind == 4);
    CHECK(back.AiDeepSeekApiKey == "sk-deepseek-roundtrip");
    CHECK(back.AiDeepSeekBaseUrl == "https://api.deepseek.example/v1");
    CHECK(back.AiModelDeepSeek == "deepseek-reasoner");
}

TEST_CASE("ConfigMigration DeepSeek keys default when absent from disk") {
    smatchet_tests::TestEnvGuard env;
    // Pre-DeepSeek config: only an unrelated top-level field. The new keys must
    // hydrate to construct-time defaults — empty key, empty base URL, model
    // "deepseek-chat" (the default in TrackerConfig).
    const std::string preDeepSeek = "{\"tracker_type\":\"Jira\"}";
    WriteConfigRaw(env, preDeepSeek);

    const TrackerConfig cfg = ConfigManager::Load();
    CHECK(cfg.AiDeepSeekApiKey.empty());
    CHECK(cfg.AiDeepSeekBaseUrl.empty());
    CHECK(cfg.AiModelDeepSeek == "deepseek-chat");
}

#if defined(_WIN32)
TEST_CASE("ConfigMigration DeepSeek legacy plaintext ai_deepseek_api_key migrates to _enc") {
    smatchet_tests::TestEnvGuard env;
    // Hand-edited legacy shape — operator dropped the plaintext key into the JSON.
    // Load() should read it via the fallback branch, flag the migration, and the
    // eager Save() at the bottom of Load() must re-encrypt to `_enc` + erase the
    // plaintext field on the next read.
    const std::string legacy = "{\"tracker_type\":\"Jira\",\"ai_deepseek_api_key\":\"sk-legacy-deepseek\"}";
    WriteConfigRaw(env, legacy);

    const TrackerConfig first = ConfigManager::Load();
    CHECK(first.AiDeepSeekApiKey == "sk-legacy-deepseek");
    // Re-load from disk after migration — the on-disk JSON should now carry
    // ai_deepseek_api_key_enc and the plaintext field should be gone.
    ConfigManager::InvalidateCache();
    const TrackerConfig second = ConfigManager::Load();
    CHECK(second.AiDeepSeekApiKey == "sk-legacy-deepseek");
}
#endif

TEST_CASE("ConfigMigration migrated_inherit_issuetype_v1=true on disk: injection skipped") {
    smatchet_tests::TestEnvGuard env;
    // User explicitly removed "issuetype" then saved (migrated_v1 stays true), the next
    // Load() must respect their choice — no re-inject.
    const std::string postRemoval = "{\"tracker_type\":\"Jira\",\"read_only_mode\":false,"
                                    "\"migrated_inherit_issuetype_v1\":true,"
                                    "\"new_issue_inherit_field_ids\":[\"priority\",\"assignee\"],"
                                    "\"new_issue_inherit_field_ids_plane\":[\"priority\",\"assignee\"]}";
    WriteConfigRaw(env, postRemoval);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedInheritIssueTypeV1 == true);
    REQUIRE(cfg.NewIssueInheritFieldIds.size() == 2);
    CHECK(cfg.NewIssueInheritFieldIds[0] == "priority");
    CHECK(cfg.NewIssueInheritFieldIds[1] == "assignee");
    CHECK_FALSE(Contains(cfg.NewIssueInheritFieldIds, "issuetype")); // user-removed; respected
    CHECK_FALSE(Contains(cfg.NewIssueInheritFieldIdsPlane, "issuetype"));
}

// --- Menu-bar shortcut keybindings — one-shot seed migration (migrated_menu_shortcuts_v1) ---
//
// KeybindingsConfig::from_json REPLACES (does not merge) the binding table, so a config saved by a
// build that predates the menu-bar shortcut defaults keeps only the bindings it knew about. Without
// the migration an upgrading user never receives Ctrl+= → ui.zoom.in et al. — the marquee "Zoom In
// doesn't work" symptom. MigrateMenuShortcutKeybindingsV1 seeds the new defaults exactly once,
// append-only, only when the (command_id, args_json) identity is absent — preserving user rebinds
// and never resurrecting a binding the user later cleared.

namespace {
int CountCommand(const KeybindingsConfig& kb, const std::string& commandId) {
    int n = 0;
    for (const Keybinding& b : kb.Bindings) {
        if (b.CommandId == commandId) {
            ++n;
        }
    }
    return n;
}
} // namespace

TEST_CASE("ConfigMigration menu shortcuts: seeds the new bindings into a pre-existing config") {
    smatchet_tests::TestEnvGuard env;
    // Config saved by a build that predates the menu-shortcut defaults: it carries a keybindings
    // block (so from_json replaces the table with just these two), and no migrated flag.
    const std::string pre = R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+B","args_json":"{\"action\":\"toggle\"}","enabled":true},
        {"command_id":"app.dock_debug.toggle","hotkey":"Ctrl+Alt+D","args_json":"{}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    // Flag flips true and the new menu-bar shortcuts are now present.
    CHECK(cfg.MigratedMenuShortcutsV1 == true);
    CHECK(cfg.Keybindings.FindBindingIndex("ui.zoom.in", "{}") >= 0);
    CHECK(cfg.Keybindings.FindBindingIndex("ui.zoom.out", "{}") >= 0);
    CHECK(cfg.Keybindings.FindBindingIndex("ui.zoom.reset", "{}") >= 0);
    // ui.open_view has no default key any more (Ctrl+Shift+V pastes as plain text), so nothing seeds it.
    CHECK(cfg.Keybindings.FindBindingIndex("ui.open_view", "{}") < 0);
    CHECK(cfg.Keybindings.FindBindingIndex("grid.clear_selection", "{}") >= 0);
    CHECK(cfg.Keybindings.FindBindingIndex("view.toggle.log", "{\"action\":\"show\"}") >= 0);
    CHECK(cfg.Keybindings.FindBindingIndex("view.toggle.backend_audit", "{\"action\":\"show\"}") >= 0);
    CHECK(cfg.Keybindings.FindBindingIndex("view.toggle.source_annotate", "{\"action\":\"toggle\"}") >= 0);

    // The Ctrl+= → ui.zoom.in default binding (the marquee "Zoom In" symptom) is restored on its key.
    const int zi = cfg.Keybindings.FindBindingIndex("ui.zoom.in", "{}");
    REQUIRE(zi >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(zi)].PrimaryHotkey() == "Ctrl+=");
    // V1 seeds whole rows straight from Defaults(), so a row seeded here arrives with the
    // full alias set already — the later zoom-alias migration has nothing left to widen.
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(zi)].Hotkeys.size() == 4);

    // Pre-existing bindings survive the seed (append-only — the migration never clobbers the table).
    CHECK(cfg.Keybindings.FindBindingIndex("app.dock_debug.toggle", "{}") >= 0);
    CHECK(cfg.Keybindings.FindBindingIndex("view.sidebar.primary", "{\"action\":\"toggle\"}") >= 0);
}

TEST_CASE("ConfigMigration menu shortcuts: respects a user rebind of a new command (no duplicate)") {
    smatchet_tests::TestEnvGuard env;
    // User already rebound Zoom In to Ctrl+Up in this build, then the migration lands. The
    // (command_id, args_json) identity matches the default, so the seed must NOT add a second
    // ui.zoom.in binding — the user's chosen key is preserved.
    const std::string pre = R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"ui.zoom.in","hotkey":"Ctrl+Up","args_json":"{}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedMenuShortcutsV1 == true);
    CHECK(CountCommand(cfg.Keybindings, "ui.zoom.in") == 1); // not duplicated
    const int zi = cfg.Keybindings.FindBindingIndex("ui.zoom.in", "{}");
    REQUIRE(zi >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(zi)].PrimaryHotkey() == "Ctrl+Up"); // user key kept
    // The other new defaults are still seeded alongside the preserved rebind.
    CHECK(cfg.Keybindings.FindBindingIndex("ui.zoom.out", "{}") >= 0);
}

TEST_CASE("ConfigMigration menu shortcuts: flag set on disk skips the seed (cleared stays cleared)") {
    smatchet_tests::TestEnvGuard env;
    // User on the current build cleared Zoom In then saved — migrated_menu_shortcuts_v1=true
    // persists. A reload must respect that choice and NOT resurrect ui.zoom.in.
    const std::string pre =
        R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,"keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+B","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedMenuShortcutsV1 == true);
    CHECK(cfg.Keybindings.FindBindingIndex("ui.zoom.in", "{}") < 0); // not resurrected
}

TEST_CASE("ConfigMigration menu shortcuts v2: seeds the Notifications reveal into a pre-existing config") {
    smatchet_tests::TestEnvGuard env;
    // Config saved by a build with V1 already applied but predating V2 (the
    // notifications → view.toggle.notifications rename + its new default chord).
    const std::string pre =
        R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,"keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+B","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedMenuShortcutsV2 == true);
    const int ni = cfg.Keybindings.FindBindingIndex("view.toggle.notifications", "{\"action\":\"show\"}");
    REQUIRE(ni >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(ni)].PrimaryHotkey() == "Ctrl+Shift+Y");
    // V1's own seeds are untouched by V2 running after it on the same load.
    CHECK(cfg.MigratedMenuShortcutsV1 == true);
}

TEST_CASE("ConfigMigration menu shortcuts v2: renames a legacy `notifications` binding in place, no duplicate") {
    smatchet_tests::TestEnvGuard env;
    // User bound the pre-rename bare `notifications` id to their own key. The rename pass
    // must move that binding onto the canonical id (hotkey / args / enabled preserved) and
    // the seed must then see the identity as taken — no second Ctrl+Shift+Y row.
    const std::string pre =
        R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,"keybindings":{"bindings":[
        {"command_id":"notifications","hotkey":"Ctrl+Alt+N","args_json":"{\"action\":\"show\"}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedMenuShortcutsV2 == true);
    CHECK(CountCommand(cfg.Keybindings, "notifications") == 0); // legacy id gone
    CHECK(CountCommand(cfg.Keybindings, "view.toggle.notifications") == 1);
    const int ni = cfg.Keybindings.FindBindingIndex("view.toggle.notifications", "{\"action\":\"show\"}");
    REQUIRE(ni >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(ni)].PrimaryHotkey() == "Ctrl+Alt+N"); // user key kept
}

TEST_CASE("ConfigMigration menu shortcuts v2: flag set on disk skips the seed (cleared stays cleared)") {
    smatchet_tests::TestEnvGuard env;
    // User on a V2 build cleared the Notifications binding then saved — the persisted flag
    // must prevent the seed from resurrecting it.
    const std::string pre =
        R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,"migrated_menu_shortcuts_v2":true,
        "keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+B","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedMenuShortcutsV2 == true);
    CHECK(cfg.Keybindings.FindBindingIndex("view.toggle.notifications", "{\"action\":\"show\"}") < 0);
}

TEST_CASE("ConfigMigration menu shortcuts: both views_dashboard arg variants seeded, idempotent on reload") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre = R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"app.dock_debug.toggle","hotkey":"Ctrl+Alt+D","args_json":"{}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig first = ConfigManager::Load();
    // The shared views_dashboard command binds two distinct args → two distinct bindings, matched
    // by exact (command, args) identity.
    CHECK(first.Keybindings.FindBindingIndex("view.toggle.views_dashboard", "{\"action\":\"show\"}") >= 0);
    CHECK(first.Keybindings.FindBindingIndex("view.toggle.views_dashboard",
                                             "{\"action\":\"show\",\"via\":\"open_project_view\"}") >= 0);
    CHECK(CountCommand(first.Keybindings, "view.toggle.views_dashboard") == 2);

    // Persist (writes migrated_menu_shortcuts_v1=true + the full table) + reload — the seed is a
    // one-shot, so the binding count does not grow on the second Load.
    const std::size_t firstCount = first.Keybindings.Bindings.size();
    ConfigManager::Save(first);
    ConfigManager::InvalidateCache();
    const TrackerConfig second = ConfigManager::Load();
    CHECK(second.MigratedMenuShortcutsV1 == true);
    CHECK(second.Keybindings.Bindings.size() == firstCount); // no duplicate seed on reload
    CHECK(CountCommand(second.Keybindings, "view.toggle.views_dashboard") == 2);
}

// --- Toolbar "Views" button: legacy view.list → Views Dashboard reveal ---
//
// Configs saved by older builds persist the toolbar's button list verbatim (from_json REPLACES the
// default), so fixing ToolbarConfig::Default() alone never reached an upgrading user: their Views
// icon kept dispatching the data-only view.list and clicking it did nothing visible.

TEST_CASE("ConfigMigration toolbar: legacy Views button (view.list) is rebound on Load, idempotent on reload") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre = R"json({"tracker_type":"Jira","toolbar":{"visible":true,"buttons":[
        {"kind":0,"icon_name":"list","tooltip":"Views","command_id":"view.list","args_json":"{}"},
        {"kind":0,"icon_name":"gear","tooltip":"Settings","command_id":"ui.settings","args_json":"{}"}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig first = ConfigManager::Load();
    REQUIRE(first.Toolbar.Buttons.size() == 2);
    CHECK(first.Toolbar.Buttons[0].CommandId == "view.toggle.views_dashboard");
    CHECK(first.Toolbar.Buttons[0].ArgsJson == "{\"action\":\"show\"}");
    CHECK(first.Toolbar.Buttons[1].CommandId == "ui.settings"); // neighbours untouched

    ConfigManager::Save(first);
    ConfigManager::InvalidateCache();
    const TrackerConfig second = ConfigManager::Load();
    REQUIRE(second.Toolbar.Buttons.size() == 2);
    CHECK(second.Toolbar.Buttons[0].CommandId == "view.toggle.views_dashboard");
    CHECK(second.Toolbar.Buttons[0].ArgsJson == "{\"action\":\"show\"}");
}

TEST_CASE("ConfigMigration toolbar: fresh config seeds the Views Dashboard button, never view.list") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira"})json");

    const TrackerConfig cfg = ConfigManager::Load();
    bool sawViews = false;
    for (const ToolbarButton& b : cfg.Toolbar.Buttons) {
        CHECK(b.CommandId != "view.list");
        if (b.Tooltip == "Views") {
            sawViews = true;
            CHECK(b.CommandId == "view.toggle.views_dashboard");
        }
    }
    CHECK(sawViews);
}

// --- Quick-create issue keybinding — one-shot seed migration (migrated_quick_create_hotkey_v1) ---
//
// Same replace-not-merge failure class as the menu-shortcut seed above: a config saved before the
// quick-create popup existed carries a keybindings block without issue.quick_create.open, so the
// Ctrl+Shift+T default would never arrive without the one-shot seed.

TEST_CASE("ConfigMigration quick-create: seeds Ctrl+Shift+T into a pre-existing config") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre = R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+B","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedQuickCreateHotkeyV1 == true);
    const int idx = cfg.Keybindings.FindBindingIndex("issue.quick_create.open", "{}");
    REQUIRE(idx >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(idx)].PrimaryHotkey() == "Ctrl+Shift+T");
    // Pre-existing bindings survive (append-only).
    CHECK(cfg.Keybindings.FindBindingIndex("view.sidebar.primary", "{\"action\":\"toggle\"}") >= 0);
}

TEST_CASE("ConfigMigration quick-create: respects a user rebind (no duplicate, key kept)") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre = R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"issue.quick_create.open","hotkey":"Ctrl+Shift+Q","args_json":"{}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedQuickCreateHotkeyV1 == true);
    CHECK(CountCommand(cfg.Keybindings, "issue.quick_create.open") == 1);
    const int idx = cfg.Keybindings.FindBindingIndex("issue.quick_create.open", "{}");
    REQUIRE(idx >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(idx)].PrimaryHotkey() == "Ctrl+Shift+Q");
}

TEST_CASE("ConfigMigration quick-create: flag set on disk skips the seed (cleared stays cleared)") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre =
        R"json({"tracker_type":"Jira","migrated_quick_create_hotkey_v1":true,"keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+B","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedQuickCreateHotkeyV1 == true);
    CHECK(cfg.Keybindings.FindBindingIndex("issue.quick_create.open", "{}") < 0); // not resurrected
}

// --- Primary-action keybindings — one-shot seed migration (migrated_action_keys_v1) ---
//
// The input UX audit (§ 4.4) gave the settings search and next/previous view default keys. A config
// saved before those commands existed carries a keybindings block without them; from_json replaces
// the table, so only the one-shot seed brings them in.

TEST_CASE("ConfigMigration action keys: seeds the three rows into a pre-existing config") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre = R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+B","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedActionKeysV1 == true);
    const struct {
        const char* command;
        const char* hotkey;
    } expected[] = {
        {"preferences.search.focus", "Ctrl+Shift+,"}, {"view.next", "Ctrl+PageDown"}, {"view.previous", "Ctrl+PageUp"}};
    for (const auto& e : expected) {
        const int idx = cfg.Keybindings.FindBindingIndex(e.command, "{}");
        REQUIRE_MESSAGE(idx >= 0, e.command);
        CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(idx)].PrimaryHotkey() == e.hotkey);
        CHECK(CountCommand(cfg.Keybindings, e.command) == 1);
    }
    CHECK(cfg.Keybindings.FindBindingIndex("view.sidebar.primary", "{\"action\":\"toggle\"}") >= 0);
}

TEST_CASE("ConfigMigration action keys: a user's own binding for one command is kept, the others seed") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre = R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.next","hotkey":"Ctrl+Alt+Right","args_json":"{}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(CountCommand(cfg.Keybindings, "view.next") == 1);
    const int next = cfg.Keybindings.FindBindingIndex("view.next", "{}");
    REQUIRE(next >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(next)].PrimaryHotkey() == "Ctrl+Alt+Right");
    CHECK(cfg.Keybindings.FindBindingIndex("view.previous", "{}") >= 0);
    CHECK(cfg.Keybindings.FindBindingIndex("preferences.search.focus", "{}") >= 0);
}

TEST_CASE("ConfigMigration action keys: flag set on disk skips the seed (removed stays removed)") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre =
        R"json({"tracker_type":"Jira","migrated_action_keys_v1":true,"keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+B","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedActionKeysV1 == true);
    CHECK(cfg.Keybindings.FindBindingIndex("view.next", "{}") < 0); // a removed binding stays removed
    CHECK(cfg.Keybindings.FindBindingIndex("view.previous", "{}") < 0);
    CHECK(cfg.Keybindings.FindBindingIndex("preferences.search.focus", "{}") < 0);
}

// --- Grid column and sort-rule keys — one-shot seed migration (migrated_grid_column_keys_v1) ---

TEST_CASE("ConfigMigration grid column keys: seeds once, keeps a held chord with its owner") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre = R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Alt+Left","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedGridColumnKeysV1 == true);
    CHECK(cfg.Keybindings.FindBindingIndex("grid.column.move_left", "{}") < 0); // the user's chord stays theirs
    const struct {
        const char* command;
        const char* hotkey;
    } expected[] = {{"grid.column.move_right", "Alt+Right"},
                    {"grid.column.narrow", "Alt+-"},
                    {"grid.column.widen", "Alt+="},
                    {"grid.sort.edit", "Shift+Alt+S"}};
    for (const auto& e : expected) {
        const int idx = cfg.Keybindings.FindBindingIndex(e.command, "{}");
        REQUIRE_MESSAGE(idx >= 0, e.command);
        CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(idx)].PrimaryHotkey() == e.hotkey);
    }
}

TEST_CASE("ConfigMigration grid column keys: flag set on disk skips the seed (removed stays removed)") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre =
        R"json({"tracker_type":"Jira","migrated_grid_column_keys_v1":true,"keybindings":{"bindings":[]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedGridColumnKeysV1 == true);
    CHECK(cfg.Keybindings.FindBindingIndex("grid.column.widen", "{}") < 0);
    CHECK(cfg.Keybindings.FindBindingIndex("grid.sort.edit", "{}") < 0);
}

// --- Read-only table column keys — one-shot seed migration (migrated_table_column_keys_v1) ---

TEST_CASE("ConfigMigration table column keys: seeds once, keeps a held chord with its owner") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","migrated_grid_column_keys_v1":true,"keybindings":{"bindings":[
        {"command_id":"view.toggle.log","hotkey":"Shift+Alt+=","args_json":"{}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedTableColumnKeysV1 == true);
    CHECK(cfg.Keybindings.FindBindingIndex("ui.table.column_grow", "{}") < 0); // the user's chord stays theirs
    const int idx = cfg.Keybindings.FindBindingIndex("ui.table.column_shrink", "{}");
    REQUIRE(idx >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(idx)].PrimaryHotkey() == "Shift+Alt+-");
    CHECK(cfg.Keybindings.FindBindingIndex("grid.column.widen", "{}") < 0); // the grid keys' own flag still holds
}

TEST_CASE("ConfigMigration table column keys: the flag survives a save, so a removed row stays removed") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","keybindings":{"bindings":[]}})json");

    TrackerConfig first = ConfigManager::Load();
    const int idx = first.Keybindings.FindBindingIndex("ui.table.column_grow", "{}");
    REQUIRE(idx >= 0);
    first.Keybindings.Bindings.erase(first.Keybindings.Bindings.begin() + idx);
    ConfigManager::Save(first);
    ConfigManager::InvalidateCache();

    const TrackerConfig second = ConfigManager::Load();
    CHECK(second.MigratedTableColumnKeysV1 == true);
    CHECK(second.Keybindings.FindBindingIndex("ui.table.column_grow", "{}") < 0);
}

// Dispatch fires every enabled binding whose chord matches a key press, so the seed must not put a
// default onto a chord an enabled binding for another command already holds (#2507).

namespace {
int CountEnabledWithHotkey(const KeybindingsConfig& kb, const std::string& hotkey) {
    int n = 0;
    for (const Keybinding& b : kb.Bindings) {
        if (b.Enabled && b.HasHotkey(hotkey)) {
            ++n;
        }
    }
    return n;
}
} // namespace

TEST_CASE("ConfigMigration action keys: a chord the user gave another command is not seeded") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre = R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+PageDown","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig first = ConfigManager::Load();

    CHECK(first.MigratedActionKeysV1 == true);
    CHECK(first.Keybindings.FindBindingIndex("view.next", "{}") < 0);
    CHECK(CountEnabledWithHotkey(first.Keybindings, "Ctrl+PageDown") == 1);
    const int user = first.Keybindings.FindBindingIndex("view.sidebar.primary", "{\"action\":\"toggle\"}");
    REQUIRE(user >= 0);
    CHECK(first.Keybindings.Bindings[static_cast<std::size_t>(user)].PrimaryHotkey() == "Ctrl+PageDown");
    const int prev = first.Keybindings.FindBindingIndex("view.previous", "{}");
    REQUIRE(prev >= 0);
    CHECK(first.Keybindings.Bindings[static_cast<std::size_t>(prev)].PrimaryHotkey() == "Ctrl+PageUp");
    const int search = first.Keybindings.FindBindingIndex("preferences.search.focus", "{}");
    REQUIRE(search >= 0);
    CHECK(first.Keybindings.Bindings[static_cast<std::size_t>(search)].PrimaryHotkey() == "Ctrl+Shift+,");

    const std::size_t firstCount = first.Keybindings.Bindings.size();
    ConfigManager::Save(first);
    ConfigManager::InvalidateCache();
    const TrackerConfig second = ConfigManager::Load();
    CHECK(second.Keybindings.FindBindingIndex("view.next", "{}") < 0);
    CHECK(second.Keybindings.Bindings.size() == firstCount);
}

TEST_CASE("ConfigMigration action keys: a chord held as an alias combo also blocks the seed") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre = R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkeys":["Ctrl+B","Ctrl+Shift+,"],"args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.Keybindings.FindBindingIndex("preferences.search.focus", "{}") < 0);
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+Shift+,") == 1);
    CHECK(cfg.Keybindings.FindBindingIndex("view.next", "{}") >= 0);
    CHECK(cfg.Keybindings.FindBindingIndex("view.previous", "{}") >= 0);
}

TEST_CASE("ConfigMigration action keys: a disabled binding on the chord does not block the seed") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre = R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+PageUp","args_json":"{\"action\":\"toggle\"}","enabled":false}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    const int prev = cfg.Keybindings.FindBindingIndex("view.previous", "{}");
    REQUIRE(prev >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(prev)].PrimaryHotkey() == "Ctrl+PageUp");
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(prev)].Enabled == true);
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+PageUp") == 1);
}

// The sibling seed migrations and the zoom widenings apply the same rule: a default chord an enabled
// binding for another command already holds is not added on top of it.

TEST_CASE("ConfigMigration grid search focus: a chord the user gave another command is not seeded") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+F","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedGridSearchFocusHotkeyV1 == true);
    const int gi = cfg.Keybindings.FindBindingIndex("grid.search.focus", "{}");
    REQUIRE(gi >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(gi)].Hotkeys == std::vector<std::string>{"/"});
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+F") == 1);
    const int user = cfg.Keybindings.FindBindingIndex("view.sidebar.primary", "{\"action\":\"toggle\"}");
    REQUIRE(user >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(user)].PrimaryHotkey() == "Ctrl+F");
}

TEST_CASE("ConfigMigration gesture keys: a held chord is dropped and a fully held row is not added") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkeys":["Delete","Shift+Alt+Down"],"args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedGestureKeysV1 == true);
    CHECK(cfg.Keybindings.FindBindingIndex("ui.list.remove", "{}") < 0);
    const int grow = cfg.Keybindings.FindBindingIndex("ui.splitter.grow", "{}");
    REQUIRE(grow >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(grow)].Hotkeys ==
          std::vector<std::string>{"Shift+Alt+Right"});
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Delete") == 1);
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Shift+Alt+Down") == 1);
    const int up = cfg.Keybindings.FindBindingIndex("ui.list.move_up", "{}");
    REQUIRE(up >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(up)].PrimaryHotkey() == "Alt+Up");
}

TEST_CASE("ConfigMigration quick-create: Ctrl+Shift+T held by another command is not seeded") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+Shift+T","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedQuickCreateHotkeyV1 == true);
    CHECK(cfg.Keybindings.FindBindingIndex("issue.quick_create.open", "{}") < 0);
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+Shift+T") == 1);
}

TEST_CASE("ConfigMigration menu shortcuts v2: Ctrl+Shift+Y held by another command is not seeded") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,"keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+Shift+Y","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedMenuShortcutsV2 == true);
    CHECK(cfg.Keybindings.FindBindingIndex("view.toggle.notifications", "{\"action\":\"show\"}") < 0);
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+Shift+Y") == 1);
}

TEST_CASE("ConfigMigration menu shortcuts: a seeded zoom row drops a chord another command holds") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+MouseWheelUp","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    const int in = cfg.Keybindings.FindBindingIndex("ui.zoom.in", "{}");
    REQUIRE(in >= 0);
    const std::vector<std::string> expectedIn = {"Ctrl+=", "Ctrl+Shift+=", "Ctrl+NumAdd"};
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(in)].Hotkeys == expectedIn);
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+MouseWheelUp") == 1);
    const int out = cfg.Keybindings.FindBindingIndex("ui.zoom.out", "{}");
    REQUIRE(out >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(out)].Hotkeys.size() == 3U);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(out)].HasHotkey("Ctrl+MouseWheelDown"));
}

TEST_CASE("ConfigMigration zoom aliases: a trimmed seed is not widened back onto held chords") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkeys":["Ctrl+Shift+=","Ctrl+NumAdd","Ctrl+MouseWheelUp"],"args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    const int in = cfg.Keybindings.FindBindingIndex("ui.zoom.in", "{}");
    REQUIRE(in >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(in)].Hotkeys == std::vector<std::string>{"Ctrl+="});
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+Shift+=") == 1);
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+NumAdd") == 1);
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+MouseWheelUp") == 1);
    CHECK(cfg.MigratedMultiHotkeyZoomV1 == true);
    CHECK(cfg.MigratedMultiHotkeyZoomV2 == true);
    CHECK(cfg.MigratedMultiHotkeyZoomV3 == true);
}

TEST_CASE("ConfigMigration zoom aliases v2: the wheel alias another command holds is not added") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,
        "migrated_menu_shortcuts_v2":true,"migrated_quick_create_hotkey_v1":true,
        "migrated_multi_hotkey_zoom_v1":true,"keybindings":{"bindings":[
        {"command_id":"ui.zoom.in","hotkeys":["Ctrl+=","Ctrl+Shift+=","Ctrl+NumAdd"],"args_json":"{}","enabled":true},
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+MouseWheelUp","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    const int in = cfg.Keybindings.FindBindingIndex("ui.zoom.in", "{}");
    REQUIRE(in >= 0);
    const std::vector<std::string> expectedIn = {"Ctrl+=", "Ctrl+Shift+=", "Ctrl+NumAdd"};
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(in)].Hotkeys == expectedIn);
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+MouseWheelUp") == 1);
    CHECK(cfg.MigratedMultiHotkeyZoomV2 == true);
}

TEST_CASE("ConfigMigration zoom aliases v3: an alias another command holds is not appended") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,
        "migrated_menu_shortcuts_v2":true,"migrated_quick_create_hotkey_v1":true,
        "migrated_multi_hotkey_zoom_v1":true,"migrated_multi_hotkey_zoom_v2":true,"keybindings":{"bindings":[
        {"command_id":"ui.zoom.in","hotkey":"Ctrl+=","args_json":"{}","enabled":true},
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+NumAdd","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    const int in = cfg.Keybindings.FindBindingIndex("ui.zoom.in", "{}");
    REQUIRE(in >= 0);
    const std::vector<std::string> expectedIn = {"Ctrl+=", "Ctrl+Shift+=", "Ctrl+MouseWheelUp"};
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(in)].Hotkeys == expectedIn);
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+NumAdd") == 1);
    CHECK(cfg.MigratedMultiHotkeyZoomV3 == true);
}

// --- Gesture-key bindings — one-shot seed migration (migrated_gesture_keys_v1) ---
//
// Same replace-not-merge failure class as the seeds above: a config saved before the gesture commands existed
// carries a keybindings block without them, so the defaults would never arrive without the one-shot seed.

TEST_CASE("ConfigMigration gesture keys: seeds the seven defaults into a pre-existing config") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre = R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+B","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedGestureKeysV1 == true);
    const char* const kIds[] = {"ui.list.move_up",    "ui.list.move_down", "ui.list.remove",   "ui.splitter.grow",
                                "ui.splitter.shrink", "view.panel.grow",   "view.panel.shrink"};
    for (const char* id : kIds) {
        CHECK_MESSAGE(cfg.Keybindings.FindBindingIndex(id, "{}") >= 0, id);
    }
    const int up = cfg.Keybindings.FindBindingIndex("ui.list.move_up", "{}");
    REQUIRE(up >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(up)].PrimaryHotkey() == "Alt+Up");
    // The two-combo rows arrive whole.
    const int grow = cfg.Keybindings.FindBindingIndex("ui.splitter.grow", "{}");
    REQUIRE(grow >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(grow)].Hotkeys.size() == 2U);
    // Pre-existing bindings survive (append-only).
    CHECK(cfg.Keybindings.FindBindingIndex("view.sidebar.primary", "{\"action\":\"toggle\"}") >= 0);
}

TEST_CASE("ConfigMigration gesture keys: respects a user rebind (no duplicate, key kept)") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre = R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"ui.list.move_up","hotkey":"Ctrl+Alt+K","args_json":"{}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(CountCommand(cfg.Keybindings, "ui.list.move_up") == 1);
    const int idx = cfg.Keybindings.FindBindingIndex("ui.list.move_up", "{}");
    REQUIRE(idx >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(idx)].PrimaryHotkey() == "Ctrl+Alt+K");
    CHECK(cfg.Keybindings.FindBindingIndex("ui.list.move_down", "{}") >= 0); // the rest still seeded
}

TEST_CASE("ConfigMigration gesture keys: flag set on disk skips the seed (cleared stays cleared)") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre =
        R"json({"tracker_type":"Jira","migrated_gesture_keys_v1":true,"keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+B","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedGestureKeysV1 == true);
    CHECK(cfg.Keybindings.FindBindingIndex("ui.list.remove", "{}") < 0); // not resurrected
}

// --- Fresh profile: the keybinding seed flags are set on the first load (#2460) ---
//
// A profile with no config JSON never reaches LoadListFields, where the one-shot seeds run, and it already
// holds every default row. The flags used to be first saved as false, so a seeded row the user cleared in the
// first session came back on the next launch (that launch has a file, so the seeds ran and found the row missing).

TEST_CASE("ConfigMigration fresh profile: marks every keybinding seed applied on the first load") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, ""); // no config JSON: the fresh-profile path

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedBugReportHotkeyV1 == true);
    CHECK(cfg.MigratedMenuShortcutsV1 == true);
    CHECK(cfg.MigratedMenuShortcutsV2 == true);
    CHECK(cfg.MigratedQuickCreateHotkeyV1 == true);
    CHECK(cfg.MigratedGestureKeysV1 == true);
    CHECK(cfg.MigratedGridSearchFocusHotkeyV1 == true);
    CHECK(cfg.MigratedMultiHotkeyZoomV1 == true);
    CHECK(cfg.MigratedMultiHotkeyZoomV2 == true);
    CHECK(cfg.MigratedMultiHotkeyZoomV3 == true);
    CHECK(cfg.MigratedActionKeysV1 == true);
    CHECK(cfg.MigratedTabKeysV1 == true);
    CHECK(cfg.MigratedGridColumnKeysV1 == true);
    CHECK(cfg.MigratedTableColumnKeysV1 == true);
    CHECK(cfg.MigratedGlobalKeysV1 == true);
    CHECK(cfg.MigratedShortcutsHelpV1 == true);
    CHECK(cfg.RepairedMigratedChordCollisionsV1 == true); // nothing ran before the flags, so nothing to repair
    // The rows the seeds would add are already there, so marking the flags loses nothing.
    CHECK(cfg.Keybindings.FindBindingIndex("ui.list.remove", "{}") >= 0);
    CHECK(cfg.Keybindings.FindBindingIndex("view.next", "{}") >= 0);
}

TEST_CASE("ConfigMigration fresh profile: a seeded binding cleared in the first session stays cleared") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, "");

    // One row from each seed that copies rows out of Defaults(): gesture, quick-create, grid search, action, table
    // column keys.
    const char* const kClearedIds[] = {"ui.list.remove", "issue.quick_create.open", "grid.search.focus", "view.next",
                                       "ui.table.column_grow"};

    TrackerConfig first = ConfigManager::Load();
    for (const char* id : kClearedIds) {
        REQUIRE_MESSAGE(first.Keybindings.RemoveBinding(id, "{}"), id);
    }
    ConfigManager::Save(first);
    ConfigManager::InvalidateCache();

    // The second launch has a file: the seeds ran here before the fix and put the rows back.
    const TrackerConfig second = ConfigManager::Load();
    for (const char* id : kClearedIds) {
        CHECK_MESSAGE(second.Keybindings.FindBindingIndex(id, "{}") < 0, id);
    }
    // A row the user did not touch is still there.
    CHECK(second.Keybindings.FindBindingIndex("ui.list.move_up", "{}") >= 0);
}

// --- Grid search focus keybinding (migrated_grid_search_focus_hotkey_v1) ---
//
// grid.search.focus (input UX audit #60) arrived after configs with a saved keybindings block
// existed; from_json replaces the table, so only the one-shot seed brings Ctrl+F and / to them.

TEST_CASE("ConfigMigration grid search focus: seeds Ctrl+F and / once, keeps a user's own key") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"ui.zoom.reset","hotkey":"Ctrl+0","args_json":"{}","enabled":true}
    ]}})json");
    const TrackerConfig seeded = ConfigManager::Load();
    CHECK(seeded.MigratedGridSearchFocusHotkeyV1 == true);
    const int si = seeded.Keybindings.FindBindingIndex("grid.search.focus", "{}");
    REQUIRE(si >= 0);
    const std::vector<std::string>& combos = seeded.Keybindings.Bindings[static_cast<std::size_t>(si)].Hotkeys;
    REQUIRE(combos.size() == 2U);
    CHECK(combos[0] == "Ctrl+F");
    CHECK(combos[1] == "/");
    CHECK(seeded.Keybindings.FindBindingIndex("ui.zoom.reset", "{}") >= 0);

    // A user who bound the command to another key before the seed ran keeps that key, alone.
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"grid.search.focus","hotkey":"Alt+S","args_json":"{}","enabled":true}
    ]}})json");
    const TrackerConfig rebound = ConfigManager::Load();
    CHECK(CountCommand(rebound.Keybindings, "grid.search.focus") == 1);
    const int ri = rebound.Keybindings.FindBindingIndex("grid.search.focus", "{}");
    REQUIRE(ri >= 0);
    CHECK(rebound.Keybindings.Bindings[static_cast<std::size_t>(ri)].PrimaryHotkey() == "Alt+S");

    // Once the flag is on disk a cleared binding stays cleared.
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","migrated_grid_search_focus_hotkey_v1":true,
        "keybindings":{"bindings":[
        {"command_id":"ui.zoom.reset","hotkey":"Ctrl+0","args_json":"{}","enabled":true}
    ]}})json");
    const TrackerConfig cleared = ConfigManager::Load();
    CHECK(cleared.Keybindings.FindBindingIndex("grid.search.focus", "{}") < 0);
}

// --- multi-combo zoom aliases (docs/plans/keybindings-multi-combo.md) ------------
// from_json REPLACES the binding table, so a config saved by a single-combo build
// keeps one combo per zoom action and would never receive the new alternatives.
// MigrateZoomHotkeyAliasesV1 widens ONLY a row still carrying exactly the legacy
// default, so a user's own zoom key survives untouched.

TEST_CASE("ConfigMigration zoom aliases: widens the legacy single-combo zoom defaults") {
    smatchet_tests::TestEnvGuard env;
    // A config saved by a build that had the zoom bindings but not the alias sets. The
    // earlier seed migrations are already flagged done, so this one acts alone.
    const std::string pre =
        R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,"migrated_menu_shortcuts_v2":true,
        "migrated_quick_create_hotkey_v1":true,"keybindings":{"bindings":[
        {"command_id":"ui.zoom.in","hotkey":"Ctrl+=","args_json":"{}","enabled":true},
        {"command_id":"ui.zoom.out","hotkey":"Ctrl+-","args_json":"{}","enabled":true},
        {"command_id":"ui.zoom.reset","hotkey":"Ctrl+0","args_json":"{}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedMultiHotkeyZoomV1 == true);

    const int zi = cfg.Keybindings.FindBindingIndex("ui.zoom.in", "{}");
    REQUIRE(zi >= 0);
    const Keybinding& zoomIn = cfg.Keybindings.Bindings[static_cast<std::size_t>(zi)];
    // V1 copies Defaults() wholesale, which now includes the mouse-wheel alias.
    REQUIRE(zoomIn.Hotkeys.size() == 4);
    CHECK(zoomIn.Hotkeys[0] == "Ctrl+=");
    CHECK(zoomIn.Hotkeys[1] == "Ctrl+Shift+="); // "Ctrl and +" on a US layout
    CHECK(zoomIn.Hotkeys[2] == "Ctrl+NumAdd");  // layout-independent keypad
    CHECK(zoomIn.Hotkeys[3] == "Ctrl+MouseWheelUp");

    const int zo = cfg.Keybindings.FindBindingIndex("ui.zoom.out", "{}");
    REQUIRE(zo >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(zo)].Hotkeys.size() == 3);

    const int zr = cfg.Keybindings.FindBindingIndex("ui.zoom.reset", "{}");
    REQUIRE(zr >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(zr)].Hotkeys.size() == 2);

    // One row per action — widening adds combos, never rows.
    CHECK(CountCommand(cfg.Keybindings, "ui.zoom.in") == 1);
}

TEST_CASE("ConfigMigration zoom aliases: a rebound or cleared zoom row is left alone") {
    smatchet_tests::TestEnvGuard env;
    // Zoom In moved to the user's own key; Zoom Out deliberately cleared. Neither is
    // the legacy default any more, so neither may be widened behind the user's back —
    // they opt in through "Reset all to defaults".
    const std::string pre =
        R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,"migrated_menu_shortcuts_v2":true,
        "migrated_quick_create_hotkey_v1":true,"keybindings":{"bindings":[
        {"command_id":"ui.zoom.in","hotkey":"Ctrl+Up","args_json":"{}","enabled":true},
        {"command_id":"ui.zoom.out","hotkey":"","args_json":"{}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedMultiHotkeyZoomV1 == true);

    const int zi = cfg.Keybindings.FindBindingIndex("ui.zoom.in", "{}");
    REQUIRE(zi >= 0);
    REQUIRE(cfg.Keybindings.Bindings[static_cast<std::size_t>(zi)].Hotkeys.size() == 1);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(zi)].Hotkeys[0] == "Ctrl+Up");

    const int zo = cfg.Keybindings.FindBindingIndex("ui.zoom.out", "{}");
    REQUIRE(zo >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(zo)].Hotkeys.empty()); // stays cleared

    // A row the user deleted stays deleted — unlike the seeding migrations, this one
    // never resurrects a missing action.
    CHECK(cfg.Keybindings.FindBindingIndex("ui.zoom.reset", "{}") < 0);
}

TEST_CASE("ConfigMigration zoom aliases: flag set on disk skips the widen") {
    smatchet_tests::TestEnvGuard env;
    // V1 flagged done with only the legacy single combo left on disk. V1 itself must
    // not re-widen; V3 (default-family append) recovers the full Defaults() set —
    // including Ctrl+MouseWheelUp — so an upgrading smatchet_config.json is not stuck.
    const std::string pre =
        R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,"migrated_menu_shortcuts_v2":true,
        "migrated_quick_create_hotkey_v1":true,"migrated_multi_hotkey_zoom_v1":true,"keybindings":{"bindings":[
        {"command_id":"ui.zoom.in","hotkey":"Ctrl+=","args_json":"{}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedMultiHotkeyZoomV1 == true);
    CHECK(cfg.MigratedMultiHotkeyZoomV3 == true);
    const int zi = cfg.Keybindings.FindBindingIndex("ui.zoom.in", "{}");
    REQUIRE(zi >= 0);
    const Keybinding& zoomIn = cfg.Keybindings.Bindings[static_cast<std::size_t>(zi)];
    REQUIRE(zoomIn.Hotkeys.size() == 4);
    CHECK(zoomIn.Hotkeys[0] == "Ctrl+=");
    CHECK(zoomIn.Hotkeys[3] == "Ctrl+MouseWheelUp");
}

TEST_CASE("ConfigMigration zoom aliases: survive a Save -> Load round-trip without growing") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre =
        R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,"migrated_menu_shortcuts_v2":true,
        "migrated_quick_create_hotkey_v1":true,"keybindings":{"bindings":[
        {"command_id":"ui.zoom.in","hotkey":"Ctrl+=","args_json":"{}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig migrated = ConfigManager::Load();
    REQUIRE(migrated.Keybindings.Bindings.size() >= 1);
    ConfigManager::Save(migrated);

    // The dual-written legacy `hotkey` scalar duplicates hotkeys[0], so the reader must
    // de-dup or every save/load cycle would grow the set.
    const TrackerConfig reloaded = ConfigManager::Load();
    const int zi = reloaded.Keybindings.FindBindingIndex("ui.zoom.in", "{}");
    REQUIRE(zi >= 0);
    const Keybinding& zoomIn = reloaded.Keybindings.Bindings[static_cast<std::size_t>(zi)];
    REQUIRE(zoomIn.Hotkeys.size() == 4);
    CHECK(zoomIn.Hotkeys[0] == "Ctrl+=");
    CHECK(zoomIn.Hotkeys[2] == "Ctrl+NumAdd");
    CHECK(zoomIn.Hotkeys[3] == "Ctrl+MouseWheelUp");
}

// --- mouse-wheel zoom aliases (MigrateZoomHotkeyAliasesV2) ----------------------
// Configs that already ran V1 keep the post-V1 (pre-wheel) 3/2-combo sets. V2 widens
// those exact sets with Ctrl+MouseWheelUp/Down; customised rows stay untouched.

TEST_CASE("ConfigMigration zoom wheel aliases: widens the post-V1 pre-wheel default sets") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre =
        R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,"migrated_menu_shortcuts_v2":true,
        "migrated_quick_create_hotkey_v1":true,"migrated_multi_hotkey_zoom_v1":true,"keybindings":{"bindings":[
        {"command_id":"ui.zoom.in","hotkeys":["Ctrl+=","Ctrl+Shift+=","Ctrl+NumAdd"],"args_json":"{}","enabled":true},
        {"command_id":"ui.zoom.out","hotkeys":["Ctrl+-","Ctrl+NumSubtract"],"args_json":"{}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedMultiHotkeyZoomV2 == true);

    const int zi = cfg.Keybindings.FindBindingIndex("ui.zoom.in", "{}");
    REQUIRE(zi >= 0);
    const Keybinding& zoomIn = cfg.Keybindings.Bindings[static_cast<std::size_t>(zi)];
    REQUIRE(zoomIn.Hotkeys.size() == 4);
    CHECK(zoomIn.Hotkeys[3] == "Ctrl+MouseWheelUp");

    const int zo = cfg.Keybindings.FindBindingIndex("ui.zoom.out", "{}");
    REQUIRE(zo >= 0);
    const Keybinding& zoomOut = cfg.Keybindings.Bindings[static_cast<std::size_t>(zo)];
    REQUIRE(zoomOut.Hotkeys.size() == 3);
    CHECK(zoomOut.Hotkeys[2] == "Ctrl+MouseWheelDown");
}

TEST_CASE("ConfigMigration zoom wheel aliases: a rebound zoom row is left alone") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre =
        R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,"migrated_menu_shortcuts_v2":true,
        "migrated_quick_create_hotkey_v1":true,"migrated_multi_hotkey_zoom_v1":true,"keybindings":{"bindings":[
        {"command_id":"ui.zoom.in","hotkey":"Ctrl+Up","args_json":"{}","enabled":true},
        {"command_id":"ui.zoom.out","hotkeys":["Ctrl+-","Ctrl+NumSubtract"],"args_json":"{}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedMultiHotkeyZoomV2 == true);

    const int zi = cfg.Keybindings.FindBindingIndex("ui.zoom.in", "{}");
    REQUIRE(zi >= 0);
    REQUIRE(cfg.Keybindings.Bindings[static_cast<std::size_t>(zi)].Hotkeys.size() == 1);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(zi)].Hotkeys[0] == "Ctrl+Up");

    // Zoom Out still on the pre-wheel default — widened.
    const int zo = cfg.Keybindings.FindBindingIndex("ui.zoom.out", "{}");
    REQUIRE(zo >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(zo)].Hotkeys.size() == 3);
}

// --- default-family zoom catch-up (MigrateZoomHotkeyAliasesV3) -------------------
// #2276's V2 only widens an exact pre-wheel default snapshot, then sets its flag
// even when it skipped. The common on-disk shape — zoom in = only Ctrl+=, zoom out
// = only Ctrl+- — is not an exact match, so V2 skips forever. V3 appends missing
// Defaults() aliases for those partial default-family rows.

TEST_CASE("ConfigMigration zoom default-family: upgrades sole legacy primary after V2 skipped") {
    smatchet_tests::TestEnvGuard env;
    // Exact shape reported for an existing smatchet_config.json after #2276: V1+V2
    // already flagged, rows still hold only the original single-combo defaults.
    const std::string pre =
        R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,"migrated_menu_shortcuts_v2":true,
        "migrated_quick_create_hotkey_v1":true,"migrated_multi_hotkey_zoom_v1":true,
        "migrated_multi_hotkey_zoom_v2":true,"keybindings":{"bindings":[
        {"command_id":"ui.zoom.in","hotkey":"Ctrl+=","args_json":"{}","enabled":true},
        {"command_id":"ui.zoom.out","hotkey":"Ctrl+-","args_json":"{}","enabled":true},
        {"command_id":"ui.zoom.reset","hotkey":"Ctrl+0","args_json":"{}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedMultiHotkeyZoomV3 == true);

    const int zi = cfg.Keybindings.FindBindingIndex("ui.zoom.in", "{}");
    REQUIRE(zi >= 0);
    const Keybinding& zoomIn = cfg.Keybindings.Bindings[static_cast<std::size_t>(zi)];
    REQUIRE(zoomIn.Hotkeys.size() == 4);
    CHECK(zoomIn.HasHotkey("Ctrl+MouseWheelUp"));
    CHECK(zoomIn.HasHotkey("Ctrl+NumAdd"));
    CHECK(zoomIn.HasHotkey("Ctrl+Shift+="));

    const int zo = cfg.Keybindings.FindBindingIndex("ui.zoom.out", "{}");
    REQUIRE(zo >= 0);
    const Keybinding& zoomOut = cfg.Keybindings.Bindings[static_cast<std::size_t>(zo)];
    REQUIRE(zoomOut.Hotkeys.size() == 3);
    CHECK(zoomOut.HasHotkey("Ctrl+-"));
    CHECK(zoomOut.HasHotkey("Ctrl+NumSubtract"));
    CHECK(zoomOut.HasHotkey("Ctrl+MouseWheelDown"));

    const int zr = cfg.Keybindings.FindBindingIndex("ui.zoom.reset", "{}");
    REQUIRE(zr >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(zr)].Hotkeys.size() == 2);
}

TEST_CASE("ConfigMigration zoom default-family: cleared empty row stays cleared") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre =
        R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,"migrated_menu_shortcuts_v2":true,
        "migrated_quick_create_hotkey_v1":true,"migrated_multi_hotkey_zoom_v1":true,
        "migrated_multi_hotkey_zoom_v2":true,"keybindings":{"bindings":[
        {"command_id":"ui.zoom.out","hotkey":"","args_json":"{}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedMultiHotkeyZoomV3 == true);
    const int zo = cfg.Keybindings.FindBindingIndex("ui.zoom.out", "{}");
    REQUIRE(zo >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(zo)].Hotkeys.empty());
}

TEST_CASE("ConfigMigration zoom default-family: custom keys outside Defaults stay untouched") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre =
        R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,"migrated_menu_shortcuts_v2":true,
        "migrated_quick_create_hotkey_v1":true,"migrated_multi_hotkey_zoom_v1":true,
        "migrated_multi_hotkey_zoom_v2":true,"keybindings":{"bindings":[
        {"command_id":"ui.zoom.in","hotkeys":["Ctrl+=","Ctrl+Up"],"args_json":"{}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedMultiHotkeyZoomV3 == true);
    const int zi = cfg.Keybindings.FindBindingIndex("ui.zoom.in", "{}");
    REQUIRE(zi >= 0);
    const Keybinding& zoomIn = cfg.Keybindings.Bindings[static_cast<std::size_t>(zi)];
    REQUIRE(zoomIn.Hotkeys.size() == 2);
    CHECK(zoomIn.Hotkeys[0] == "Ctrl+=");
    CHECK(zoomIn.Hotkeys[1] == "Ctrl+Up");
    CHECK_FALSE(zoomIn.HasHotkey("Ctrl+MouseWheelUp"));
}

TEST_CASE("ConfigMigration zoom default-family: a row trimmed to some defaults stays trimmed") {
    smatchet_tests::TestEnvGuard env;
    // V2 already ran, so a pre-wheel keyboard set here is a row the user trimmed (the
    // wheel combo removed because it clashes with scroll). V3 must not add it back.
    const std::string pre =
        R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,"migrated_menu_shortcuts_v2":true,
        "migrated_quick_create_hotkey_v1":true,"migrated_multi_hotkey_zoom_v1":true,
        "migrated_multi_hotkey_zoom_v2":true,"keybindings":{"bindings":[
        {"command_id":"ui.zoom.in","hotkeys":["Ctrl+=","Ctrl+Shift+=","Ctrl+NumAdd"],"args_json":"{}","enabled":true},
        {"command_id":"ui.zoom.out","hotkeys":["Ctrl+-","Ctrl+NumSubtract"],"args_json":"{}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedMultiHotkeyZoomV3 == true);
    const int zi = cfg.Keybindings.FindBindingIndex("ui.zoom.in", "{}");
    REQUIRE(zi >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(zi)].Hotkeys.size() == 3);
    CHECK_FALSE(cfg.Keybindings.Bindings[static_cast<std::size_t>(zi)].HasHotkey("Ctrl+MouseWheelUp"));
    const int zo = cfg.Keybindings.FindBindingIndex("ui.zoom.out", "{}");
    REQUIRE(zo >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(zo)].Hotkeys.size() == 2);
}

TEST_CASE("ConfigMigration zoom default-family: flag set on disk skips the append") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre =
        R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,"migrated_menu_shortcuts_v2":true,
        "migrated_quick_create_hotkey_v1":true,"migrated_multi_hotkey_zoom_v1":true,
        "migrated_multi_hotkey_zoom_v2":true,"migrated_multi_hotkey_zoom_v3":true,"keybindings":{"bindings":[
        {"command_id":"ui.zoom.in","hotkey":"Ctrl+=","args_json":"{}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedMultiHotkeyZoomV3 == true);
    const int zi = cfg.Keybindings.FindBindingIndex("ui.zoom.in", "{}");
    REQUIRE(zi >= 0);
    CHECK(cfg.Keybindings.Bindings[static_cast<std::size_t>(zi)].Hotkeys.size() == 1);
}

// repaired_migrated_chord_collisions_v1: configs whose seed / widen migrations ran before they
// skipped held chords (#2507) can hold one chord on two enabled commands. Every fixture below writes
// the shape such a build saved, with the relevant migrated_* flag already true, so the fixed
// migrations skip and only the repair can change the table.

namespace {
std::vector<std::string> HotkeysOf(const KeybindingsConfig& kb, const char* commandId, const char* argsJson) {
    const int idx = kb.FindBindingIndex(commandId, argsJson);
    return idx >= 0 ? kb.Bindings[static_cast<std::size_t>(idx)].Hotkeys : std::vector<std::string>{"<missing>"};
}
} // namespace

TEST_CASE("ConfigMigration chord repair: an action-keys seed on a chord the user gave another command is removed") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","migrated_action_keys_v1":true,"keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+PageDown","args_json":"{\"action\":\"toggle\"}","enabled":true},
        {"command_id":"view.next","hotkey":"Ctrl+PageDown","args_json":"{}","enabled":true},
        {"command_id":"view.previous","hotkey":"Ctrl+PageUp","args_json":"{}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.RepairedMigratedChordCollisionsV1 == true);
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+PageDown") == 1);
    CHECK(HotkeysOf(cfg.Keybindings, "view.sidebar.primary", "{\"action\":\"toggle\"}") ==
          std::vector<std::string>{"Ctrl+PageDown"});
    CHECK(cfg.Keybindings.FindBindingIndex("view.next", "{}") < 0); // left with no combo, so erased
    CHECK(HotkeysOf(cfg.Keybindings, "view.previous", "{}") == std::vector<std::string>{"Ctrl+PageUp"});
}

TEST_CASE("ConfigMigration chord repair: a zoom alias another command holds is removed, the others stay") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,
        "migrated_multi_hotkey_zoom_v1":true,"migrated_multi_hotkey_zoom_v2":true,"migrated_multi_hotkey_zoom_v3":true,
        "keybindings":{"bindings":[
        {"command_id":"ui.zoom.in","hotkeys":["Ctrl+=","Ctrl+Shift+=","Ctrl+NumAdd","Ctrl+MouseWheelUp"],"args_json":"{}","enabled":true},
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+NumAdd","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(HotkeysOf(cfg.Keybindings, "ui.zoom.in", "{}") ==
          std::vector<std::string>{"Ctrl+=", "Ctrl+Shift+=", "Ctrl+MouseWheelUp"});
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+NumAdd") == 1);
    CHECK(HotkeysOf(cfg.Keybindings, "view.sidebar.primary", "{\"action\":\"toggle\"}") ==
          std::vector<std::string>{"Ctrl+NumAdd"});
}

TEST_CASE("ConfigMigration chord repair: the quick-create seed yields to the user's legacy bug-report key") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","migrated_bugreport_hotkey_v1":true,
        "migrated_quick_create_hotkey_v1":true,"keybindings":{"bindings":[
        {"command_id":"app.bug_report.open","hotkey":"Ctrl+Shift+T","args_json":"{}","enabled":true},
        {"command_id":"issue.quick_create.open","hotkey":"Ctrl+Shift+T","args_json":"{}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.Keybindings.FindBindingIndex("issue.quick_create.open", "{}") < 0);
    CHECK(HotkeysOf(cfg.Keybindings, "app.bug_report.open", "{}") == std::vector<std::string>{"Ctrl+Shift+T"});
}

// The bug-report fold runs on this same load (its flag is still false on disk) and lands on a
// quick-create row an earlier build seeded. The repair runs after every migration, so it sees it.
TEST_CASE("ConfigMigration chord repair: a same-load bug-report fold onto an earlier seed is repaired") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","bugreport_hotkey":"Ctrl+Shift+T",
        "migrated_quick_create_hotkey_v1":true,"keybindings":{"bindings":[
        {"command_id":"issue.quick_create.open","hotkey":"Ctrl+Shift+T","args_json":"{}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedBugReportHotkeyV1 == true);
    CHECK(HotkeysOf(cfg.Keybindings, "app.bug_report.open", "{}") == std::vector<std::string>{"Ctrl+Shift+T"});
    CHECK(cfg.Keybindings.FindBindingIndex("issue.quick_create.open", "{}") < 0);
}

TEST_CASE("ConfigMigration chord repair: Ctrl+O on Open Project View yields to a custom Ctrl+O") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,"keybindings":{"bindings":[
        {"command_id":"ui.command_palette","hotkey":"Ctrl+O","args_json":"{}","enabled":true},
        {"command_id":"view.toggle.views_dashboard","hotkey":"Ctrl+O","args_json":"{\"action\":\"show\",\"via\":\"open_project_view\"}","enabled":true},
        {"command_id":"view.toggle.views_dashboard","hotkey":"Ctrl+Shift+E","args_json":"{\"action\":\"show\"}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.Keybindings.FindBindingIndex("view.toggle.views_dashboard",
                                           "{\"action\":\"show\",\"via\":\"open_project_view\"}") < 0);
    CHECK(HotkeysOf(cfg.Keybindings, "view.toggle.views_dashboard", "{\"action\":\"show\"}") ==
          std::vector<std::string>{"Ctrl+Shift+E"});
    CHECK(HotkeysOf(cfg.Keybindings, "ui.command_palette", "{}") == std::vector<std::string>{"Ctrl+O"});
}

// The product decision, pinned: the data cannot tell a seeded collision from a double binding the
// user made by hand after the seed (here: giving the log panel "/" while the seeded search row
// still held it). Both are resolved the same way: the non-default holder keeps the chord.
TEST_CASE("ConfigMigration chord repair: a deliberate double binding made after the seed is resolved the same way") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env,
                   R"json({"tracker_type":"Jira","migrated_grid_search_focus_hotkey_v1":true,"keybindings":{"bindings":[
        {"command_id":"grid.search.focus","hotkeys":["Ctrl+F","/"],"args_json":"{}","enabled":true},
        {"command_id":"view.toggle.log","hotkeys":["Ctrl+Shift+U","/"],"args_json":"{\"action\":\"show\"}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(HotkeysOf(cfg.Keybindings, "grid.search.focus", "{}") == std::vector<std::string>{"Ctrl+F"});
    CHECK(HotkeysOf(cfg.Keybindings, "view.toggle.log", "{\"action\":\"show\"}") ==
          std::vector<std::string>{"Ctrl+Shift+U", "/"});
}

// Guards: shapes the repair must leave alone. Each also checks the pass ran (the repaired flag).

TEST_CASE("ConfigMigration chord repair: a conflict between two non-default chords is left alone") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","migrated_action_keys_v1":true,"keybindings":{"bindings":[
        {"command_id":"view.next","hotkey":"Ctrl+Alt+N","args_json":"{}","enabled":true},
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+Alt+N","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.RepairedMigratedChordCollisionsV1 == true);
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+Alt+N") == 2);
}

TEST_CASE("ConfigMigration chord repair: a disabled row on the chord does not trigger a removal") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","migrated_action_keys_v1":true,"keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+PageDown","args_json":"{\"action\":\"toggle\"}","enabled":false},
        {"command_id":"view.next","hotkey":"Ctrl+PageDown","args_json":"{}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.RepairedMigratedChordCollisionsV1 == true);
    CHECK(HotkeysOf(cfg.Keybindings, "view.next", "{}") == std::vector<std::string>{"Ctrl+PageDown"});
}

// The mirror of the attribution rule: the eligible row holds the chord as a NON-default (the user
// moved view.next to Ctrl+B), and the other row holds it as its own default. Neither copy is a seed.
TEST_CASE("ConfigMigration chord repair: an eligible row holding the chord as a non-default is left alone") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","migrated_action_keys_v1":true,"keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+B","args_json":"{\"action\":\"toggle\"}","enabled":true},
        {"command_id":"view.next","hotkey":"Ctrl+B","args_json":"{}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.RepairedMigratedChordCollisionsV1 == true);
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+B") == 2);
    CHECK(HotkeysOf(cfg.Keybindings, "view.next", "{}") == std::vector<std::string>{"Ctrl+B"});
}

TEST_CASE("ConfigMigration chord repair: the repaired flag set on disk skips the repair") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","migrated_action_keys_v1":true,
        "repaired_migrated_chord_collisions_v1":true,"keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+PageDown","args_json":"{\"action\":\"toggle\"}","enabled":true},
        {"command_id":"view.next","hotkey":"Ctrl+PageDown","args_json":"{}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.RepairedMigratedChordCollisionsV1 == true);
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+PageDown") == 2);
}

TEST_CASE("ConfigMigration chord repair: no migrated flag on disk means nothing is eligible") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+PageDown","args_json":"{\"action\":\"toggle\"}","enabled":true},
        {"command_id":"view.next","hotkey":"Ctrl+PageDown","args_json":"{}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.RepairedMigratedChordCollisionsV1 == true);
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+PageDown") == 2);
}

TEST_CASE("ConfigMigration chord repair: a zoom row already empty on disk is not erased") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,
        "migrated_multi_hotkey_zoom_v1":true,"migrated_multi_hotkey_zoom_v2":true,"migrated_multi_hotkey_zoom_v3":true,
        "keybindings":{"bindings":[
        {"command_id":"ui.zoom.in","hotkeys":[],"hotkey":"","args_json":"{}","enabled":true},
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+=","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.RepairedMigratedChordCollisionsV1 == true);
    CHECK(HotkeysOf(cfg.Keybindings, "ui.zoom.in", "{}").empty());
}

// Until something saves, the repaired flag is not on disk, so every load repairs the same on-disk
// table again; each run must give the same table. After a save the flag is persisted and the saved
// (repaired) table round-trips unchanged.
TEST_CASE("ConfigMigration chord repair: re-running on an unsaved config and after a save gives the same table") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","migrated_menu_shortcuts_v1":true,
        "migrated_multi_hotkey_zoom_v1":true,"migrated_multi_hotkey_zoom_v2":true,"migrated_multi_hotkey_zoom_v3":true,
        "migrated_action_keys_v1":true,"keybindings":{"bindings":[
        {"command_id":"ui.zoom.in","hotkeys":["Ctrl+=","Ctrl+Shift+=","Ctrl+NumAdd","Ctrl+MouseWheelUp"],"args_json":"{}","enabled":true},
        {"command_id":"view.sidebar.primary","hotkeys":["Ctrl+NumAdd","Ctrl+PageDown"],"args_json":"{\"action\":\"toggle\"}","enabled":true},
        {"command_id":"view.next","hotkey":"Ctrl+PageDown","args_json":"{}","enabled":true}
    ]}})json");

    const TrackerConfig first = ConfigManager::Load();
    ConfigManager::InvalidateCache();
    const TrackerConfig again = ConfigManager::Load(); // nothing saved in between
    CHECK_FALSE(ConfigManager::LoadMergedConfigJson().contains("repaired_migrated_chord_collisions_v1"));

    REQUIRE(first.Keybindings.Bindings.size() == again.Keybindings.Bindings.size());
    for (std::size_t i = 0; i < first.Keybindings.Bindings.size(); ++i) {
        CHECK(first.Keybindings.Bindings[i].CommandId == again.Keybindings.Bindings[i].CommandId);
        CHECK(first.Keybindings.Bindings[i].Hotkeys == again.Keybindings.Bindings[i].Hotkeys);
    }
    CHECK(HotkeysOf(first.Keybindings, "ui.zoom.in", "{}") ==
          std::vector<std::string>{"Ctrl+=", "Ctrl+Shift+=", "Ctrl+MouseWheelUp"});
    CHECK(first.Keybindings.FindBindingIndex("view.next", "{}") < 0);

    ConfigManager::Save(first);
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::LoadMergedConfigJson().value("repaired_migrated_chord_collisions_v1", false) == true);
    const TrackerConfig saved = ConfigManager::Load();
    CHECK(saved.RepairedMigratedChordCollisionsV1 == true);
    REQUIRE(saved.Keybindings.Bindings.size() == first.Keybindings.Bindings.size());
    for (std::size_t i = 0; i < first.Keybindings.Bindings.size(); ++i) {
        CHECK(first.Keybindings.Bindings[i].CommandId == saved.Keybindings.Bindings[i].CommandId);
        CHECK(first.Keybindings.Bindings[i].Hotkeys == saved.Keybindings.Bindings[i].Hotkeys);
    }
}

// A fresh profile saves every seed flag true (#2460), so without the repaired flag also set the next load
// would treat the user's own double binding as an old migration's collision and strip the default chord.
TEST_CASE("ConfigMigration chord repair: a fresh profile's own double binding is left alone") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, "");

    TrackerConfig first = ConfigManager::Load();
    REQUIRE(HotkeysOf(first.Keybindings, "view.next", "{}") == std::vector<std::string>{"Ctrl+PageDown"});
    Keybinding mine;
    mine.CommandId = "view.toggle.performance";
    mine.Hotkeys = {"Ctrl+PageDown"};
    first.Keybindings.Bindings.push_back(mine);
    ConfigManager::Save(first);
    ConfigManager::InvalidateCache();

    const TrackerConfig second = ConfigManager::Load();
    CHECK(HotkeysOf(second.Keybindings, "view.next", "{}") == std::vector<std::string>{"Ctrl+PageDown"});
    CHECK(HotkeysOf(second.Keybindings, "view.toggle.performance", "{}") == std::vector<std::string>{"Ctrl+PageDown"});
}

// --- Tab keys — one-shot seed migration (migrated_tab_keys_v1) ---
//
// INPUT_UX_AUDIT.md #143-#145 gave the grid tabs default keys. A config saved before they existed carries a
// keybindings block without them; from_json replaces the table, so only the one-shot seed brings them in.
// The nine pane.focus rows differ only in their args, so the seed keys on (command id, args).

TEST_CASE("ConfigMigration tab keys: seeds close, new, next, previous and the nine focus rows") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre = R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+B","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedTabKeysV1 == true);
    CHECK(HotkeysOf(cfg.Keybindings, "pane.close", "{}") == std::vector<std::string>{"Ctrl+W", "Ctrl+F4"});
    CHECK(HotkeysOf(cfg.Keybindings, "pane.new", "{}") == std::vector<std::string>{"Ctrl+T"});
    CHECK(HotkeysOf(cfg.Keybindings, "pane.next", "{}") == std::vector<std::string>{"Ctrl+Tab"});
    CHECK(HotkeysOf(cfg.Keybindings, "pane.prev", "{}") == std::vector<std::string>{"Ctrl+Shift+Tab"});
    for (int n = 1; n <= 8; ++n) {
        const std::string args = "{\"index\":" + std::to_string(n) + "}";
        INFO(args);
        CHECK(HotkeysOf(cfg.Keybindings, "pane.focus", args.c_str()) ==
              std::vector<std::string>{"Ctrl+" + std::to_string(n)});
    }
    CHECK(HotkeysOf(cfg.Keybindings, "pane.focus", "{\"last\":true}") == std::vector<std::string>{"Ctrl+9"});
    CHECK(CountCommand(cfg.Keybindings, "pane.focus") == 9);
    CHECK(CountCommand(cfg.Keybindings, "pane.reopen") == 0); // Ctrl+Shift+T stays Quick Create
}

TEST_CASE("ConfigMigration tab keys: a chord the user gave another command is not seeded") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre = R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.toggle.log","hotkey":"Ctrl+W","args_json":"{\"action\":\"show\"}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    // Ctrl+W is the user's; pane.close still gets its other chord, and Ctrl+W fires one command.
    CHECK(HotkeysOf(cfg.Keybindings, "pane.close", "{}") == std::vector<std::string>{"Ctrl+F4"});
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+W") == 1);
}

TEST_CASE("ConfigMigration tab keys: flag set on disk skips the seed (removed stays removed)") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre = R"json({"tracker_type":"Jira","migrated_tab_keys_v1":true,"keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+B","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedTabKeysV1 == true);
    CHECK(CountCommand(cfg.Keybindings, "pane.close") == 0);
    CHECK(CountCommand(cfg.Keybindings, "pane.focus") == 0);
}

TEST_CASE("ConfigMigration tab keys: a fresh profile gets the rows once and keeps a cleared one cleared") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, "");

    TrackerConfig first = ConfigManager::Load();
    REQUIRE(HotkeysOf(first.Keybindings, "pane.new", "{}") == std::vector<std::string>{"Ctrl+T"});
    const int idx = first.Keybindings.FindBindingIndex("pane.new", "{}");
    first.Keybindings.Bindings.erase(first.Keybindings.Bindings.begin() + idx);
    ConfigManager::Save(first);
    ConfigManager::InvalidateCache();

    const TrackerConfig second = ConfigManager::Load();
    CHECK(second.MigratedTabKeysV1 == true);
    CHECK(CountCommand(second.Keybindings, "pane.new") == 0);
}

// --- App-wide action keys — one-shot migration (migrated_global_keys_v1) ---
//
// INPUT_UX_AUDIT.md #147-#151, #157. Three steps: seed the new rows, add Ctrl+K to a palette row that still holds
// exactly Ctrl+Shift+P, and drop the shipped ui.open_view row (Ctrl+Shift+V pastes as plain text now). A row the
// user changed, disabled or cleared is never touched, and a chord another command holds is never taken.

TEST_CASE("ConfigMigration global keys: seeds the refresh, new issue, save and dashboard rows") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre = R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+B","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedGlobalKeysV1 == true);
    CHECK(HotkeysOf(cfg.Keybindings, "view.refresh_active", "{}") == std::vector<std::string>{"F5", "Ctrl+R"});
    CHECK(HotkeysOf(cfg.Keybindings, "view.refresh_active", "{\"full\":true}") ==
          std::vector<std::string>{"Ctrl+Shift+R", "Ctrl+F5"});
    CHECK(HotkeysOf(cfg.Keybindings, "issue.new_draft", "{}") == std::vector<std::string>{"Ctrl+N"});
    CHECK(HotkeysOf(cfg.Keybindings, "view.save_active", "{}") == std::vector<std::string>{"Ctrl+S"});
    CHECK(HotkeysOf(cfg.Keybindings, "view.save_as_new", "{}") == std::vector<std::string>{"Ctrl+Shift+S"});
    CHECK(HotkeysOf(cfg.Keybindings, "view.dashboard.new_view", "{}") == std::vector<std::string>{"Alt+N"});
    CHECK(HotkeysOf(cfg.Keybindings, "view.dashboard.apply", "{}") == std::vector<std::string>{"Ctrl+Enter"});
    CHECK(CountCommand(cfg.Keybindings, "view.refresh_active") == 2);
}

TEST_CASE("ConfigMigration global keys: the palette row gains Ctrl+K only while it is exactly the shipped one") {
    {
        smatchet_tests::TestEnvGuard env;
        WriteConfigRaw(env, R"json({"tracker_type":"Jira","keybindings":{"bindings":[
            {"command_id":"ui.command_palette","hotkey":"Ctrl+Shift+P","args_json":"{}","enabled":true}
        ]}})json");
        const TrackerConfig cfg = ConfigManager::Load();
        CHECK(HotkeysOf(cfg.Keybindings, "ui.command_palette", "{}") ==
              std::vector<std::string>{"Ctrl+Shift+P", "Ctrl+K"});
    }
    {
        smatchet_tests::TestEnvGuard env; // the user moved it: theirs to keep
        WriteConfigRaw(env, R"json({"tracker_type":"Jira","keybindings":{"bindings":[
            {"command_id":"ui.command_palette","hotkey":"Ctrl+Shift+O","args_json":"{}","enabled":true}
        ]}})json");
        const TrackerConfig cfg = ConfigManager::Load();
        CHECK(HotkeysOf(cfg.Keybindings, "ui.command_palette", "{}") == std::vector<std::string>{"Ctrl+Shift+O"});
    }
    {
        smatchet_tests::TestEnvGuard env; // the user cleared it: stays cleared
        WriteConfigRaw(env, R"json({"tracker_type":"Jira","keybindings":{"bindings":[
            {"command_id":"ui.command_palette","hotkey":"","hotkeys":[],"args_json":"{}","enabled":true}
        ]}})json");
        const TrackerConfig cfg = ConfigManager::Load();
        CHECK(HotkeysOf(cfg.Keybindings, "ui.command_palette", "{}").empty());
    }
    {
        smatchet_tests::TestEnvGuard env; // Ctrl+K is the user's on another command: not taken
        WriteConfigRaw(env, R"json({"tracker_type":"Jira","keybindings":{"bindings":[
            {"command_id":"ui.command_palette","hotkey":"Ctrl+Shift+P","args_json":"{}","enabled":true},
            {"command_id":"view.toggle.log","hotkey":"Ctrl+K","args_json":"{\"action\":\"show\"}","enabled":true}
        ]}})json");
        const TrackerConfig cfg = ConfigManager::Load();
        CHECK(HotkeysOf(cfg.Keybindings, "ui.command_palette", "{}") == std::vector<std::string>{"Ctrl+Shift+P"});
        CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+K") == 1);
    }
}

TEST_CASE("ConfigMigration global keys: only the untouched ui.open_view row loses Ctrl+Shift+V") {
    {
        smatchet_tests::TestEnvGuard env;
        WriteConfigRaw(env, R"json({"tracker_type":"Jira","keybindings":{"bindings":[
            {"command_id":"ui.open_view","hotkey":"Ctrl+Shift+V","args_json":"{}","enabled":true}
        ]}})json");
        const TrackerConfig cfg = ConfigManager::Load();
        CHECK(CountCommand(cfg.Keybindings, "ui.open_view") == 0);
        CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+Shift+V") == 0);
    }
    {
        smatchet_tests::TestEnvGuard env; // rebound by the user
        WriteConfigRaw(env, R"json({"tracker_type":"Jira","keybindings":{"bindings":[
            {"command_id":"ui.open_view","hotkey":"Ctrl+Shift+W","args_json":"{}","enabled":true}
        ]}})json");
        const TrackerConfig cfg = ConfigManager::Load();
        CHECK(HotkeysOf(cfg.Keybindings, "ui.open_view", "{}") == std::vector<std::string>{"Ctrl+Shift+W"});
    }
    {
        smatchet_tests::TestEnvGuard env; // switched off by the user: the row stays, still off
        WriteConfigRaw(env, R"json({"tracker_type":"Jira","keybindings":{"bindings":[
            {"command_id":"ui.open_view","hotkey":"Ctrl+Shift+V","args_json":"{}","enabled":false}
        ]}})json");
        const TrackerConfig cfg = ConfigManager::Load();
        CHECK(CountCommand(cfg.Keybindings, "ui.open_view") == 1);
    }
}

TEST_CASE("ConfigMigration global keys: a binding or a chord the user already has is kept") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre = R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.refresh_active","hotkey":"F6","args_json":"{}","enabled":true},
        {"command_id":"view.toggle.log","hotkey":"Ctrl+N","args_json":"{\"action\":\"show\"}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    // The user's own refresh binding stays as it is; the full-download row is a separate identity and is seeded.
    CHECK(HotkeysOf(cfg.Keybindings, "view.refresh_active", "{}") == std::vector<std::string>{"F6"});
    CHECK(HotkeysOf(cfg.Keybindings, "view.refresh_active", "{\"full\":true}") ==
          std::vector<std::string>{"Ctrl+Shift+R", "Ctrl+F5"});
    // Ctrl+N is theirs: issue.new_draft has no other chord, so no row is added, and the chord fires one command.
    CHECK(CountCommand(cfg.Keybindings, "issue.new_draft") == 0);
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "Ctrl+N") == 1);
}

TEST_CASE("ConfigMigration global keys: flag set on disk skips the migration (removed stays removed)") {
    smatchet_tests::TestEnvGuard env;
    const std::string pre = R"json({"tracker_type":"Jira","migrated_global_keys_v1":true,"keybindings":{"bindings":[
        {"command_id":"ui.command_palette","hotkey":"Ctrl+Shift+P","args_json":"{}","enabled":true},
        {"command_id":"ui.open_view","hotkey":"Ctrl+Shift+V","args_json":"{}","enabled":true}
    ]}})json";
    WriteConfigRaw(env, pre);

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedGlobalKeysV1 == true);
    CHECK(CountCommand(cfg.Keybindings, "view.save_active") == 0);
    CHECK(HotkeysOf(cfg.Keybindings, "ui.command_palette", "{}") == std::vector<std::string>{"Ctrl+Shift+P"});
    CHECK(CountCommand(cfg.Keybindings, "ui.open_view") == 1);
}

TEST_CASE("ConfigMigration global keys: a fresh profile gets the rows once and keeps a cleared one cleared") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, "");

    TrackerConfig first = ConfigManager::Load();
    REQUIRE(HotkeysOf(first.Keybindings, "issue.new_draft", "{}") == std::vector<std::string>{"Ctrl+N"});
    CHECK(HotkeysOf(first.Keybindings, "ui.command_palette", "{}") ==
          std::vector<std::string>{"Ctrl+Shift+P", "Ctrl+K"});
    CHECK(CountCommand(first.Keybindings, "ui.open_view") == 0);
    const int idx = first.Keybindings.FindBindingIndex("issue.new_draft", "{}");
    first.Keybindings.Bindings.erase(first.Keybindings.Bindings.begin() + idx);
    ConfigManager::Save(first);
    ConfigManager::InvalidateCache();

    const TrackerConfig second = ConfigManager::Load();
    CHECK(second.MigratedGlobalKeysV1 == true);
    CHECK(CountCommand(second.Keybindings, "issue.new_draft") == 0);
}

// --- Keyboard shortcuts page — one-shot seed (migrated_shortcuts_help_v1) ---
//
// INPUT_UX_AUDIT.md #158: F1 and ? open the shortcut list. An older config gets the row once; a chord another
// command already holds is never taken.

TEST_CASE("ConfigMigration shortcuts help: seeds F1 and ? on an older config") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","migrated_global_keys_v1":true,"keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+B","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedShortcutsHelpV1 == true);
    CHECK(HotkeysOf(cfg.Keybindings, "app.shortcuts.open", "{}") == std::vector<std::string>{"F1", "Shift+/"});
}

TEST_CASE("ConfigMigration shortcuts help: a chord the user already has is kept") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.toggle.log","hotkey":"F1","args_json":"{\"action\":\"show\"}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(HotkeysOf(cfg.Keybindings, "app.shortcuts.open", "{}") == std::vector<std::string>{"Shift+/"});
    CHECK(CountEnabledWithHotkey(cfg.Keybindings, "F1") == 1);
}

TEST_CASE("ConfigMigration shortcuts help: flag set on disk skips the seed (removed stays removed)") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","migrated_shortcuts_help_v1":true,"keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+B","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json");

    const TrackerConfig cfg = ConfigManager::Load();

    CHECK(cfg.MigratedShortcutsHelpV1 == true);
    CHECK(CountCommand(cfg.Keybindings, "app.shortcuts.open") == 0);
}

TEST_CASE("ConfigMigration shortcuts help: a fresh profile gets the row once and keeps a removed one removed") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, "");

    TrackerConfig first = ConfigManager::Load();
    REQUIRE(HotkeysOf(first.Keybindings, "app.shortcuts.open", "{}") == std::vector<std::string>{"F1", "Shift+/"});
    const int idx = first.Keybindings.FindBindingIndex("app.shortcuts.open", "{}");
    first.Keybindings.Bindings.erase(first.Keybindings.Bindings.begin() + idx);
    ConfigManager::Save(first);
    ConfigManager::InvalidateCache();

    const TrackerConfig second = ConfigManager::Load();
    CHECK(second.MigratedShortcutsHelpV1 == true);
    CHECK(CountCommand(second.Keybindings, "app.shortcuts.open") == 0);
}

// --- Every keybinding seed on one load ---
//
// The cases above run one seed each. A config older than all of them needs every seed in the same load, in the
// order LoadListFields calls them, and each must set its own flag.

namespace {

int CountIdentity(const KeybindingsConfig& kb, const Keybinding& row) {
    return static_cast<int>(std::count_if(kb.Bindings.begin(), kb.Bindings.end(), [&row](const Keybinding& b) {
        return b.CommandId == row.CommandId && b.ArgsJson == row.ArgsJson;
    }));
}

// Default rows older than the first seed: a config that lacks one removed it, so no load adds it back.
bool IsNeverSeeded(const std::string& commandId) {
    static const char* const kIds[] = {
        "view.sidebar.primary",    "view.sidebar.secondary",      "view.panel.bottom",       "view.assistant",
        "view.toggle.performance", "view.toggle.plan_doc_viewer", "view.toggle.bulk_import", "view.toggle.bulk_export",
        "view.toggle.mcp_server",  "view.toggle.scripts",         "view.toggle.preferences", "app.dock_debug.toggle",
        "app.fullscreen.toggle",   "ui.command_palette",          "app.bug_report.open"};
    return std::any_of(std::begin(kIds), std::end(kIds), [&commandId](const char* id) { return commandId == id; });
}

} // namespace

TEST_CASE("ConfigMigration all key seeds: one load adds every seeded default row once, a removed row stays removed") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigRaw(env, R"json({"tracker_type":"Jira","keybindings":{"bindings":[
        {"command_id":"view.sidebar.primary","hotkey":"Ctrl+B","args_json":"{\"action\":\"toggle\"}","enabled":true}
    ]}})json");

    TrackerConfig cfg = ConfigManager::Load();

    // Every default row, so a row added later fails here until a seed carries it to older configs (or it is listed
    // in IsNeverSeeded).
    const KeybindingsConfig defaults = KeybindingsConfig::Defaults();
    int seededRows = 0;
    for (const Keybinding& def : defaults.Bindings) {
        if (IsNeverSeeded(def.CommandId)) {
            continue;
        }
        ++seededRows;
        INFO(def.CommandId, " ", def.ArgsJson);
        CHECK(CountIdentity(cfg.Keybindings, def) == 1);
        // No chord lost to another seed: the row keeps every combo it ships with.
        CHECK(HotkeysOf(cfg.Keybindings, def.CommandId.c_str(), def.ArgsJson.c_str()) == def.Hotkeys);
    }
    CHECK(seededRows > 0);

    // Each seed saved its own flag: with the seeded rows removed, a seed that ran again would add them back.
    std::vector<Keybinding>& rows = cfg.Keybindings.Bindings;
    rows.erase(
        std::remove_if(rows.begin(), rows.end(), [](const Keybinding& b) { return !IsNeverSeeded(b.CommandId); }),
        rows.end());
    REQUIRE_FALSE(rows.empty());
    ConfigManager::Save(cfg);
    ConfigManager::InvalidateCache();
    const TrackerConfig second = ConfigManager::Load();
    REQUIRE_FALSE(second.Keybindings.Bindings.empty()); // or the loop below checks nothing
    for (const Keybinding& b : second.Keybindings.Bindings) {
        INFO(b.CommandId, " ", b.ArgsJson);
        CHECK(IsNeverSeeded(b.CommandId));
    }
}
