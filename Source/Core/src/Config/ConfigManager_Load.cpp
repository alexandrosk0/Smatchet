// ConfigManager::Load(CliOverrides) + LoadAnnotateAnalysis and the load-side field / enum / list /
// migration helpers, split out of ConfigManager.cpp for the god-file-splits partition. Behavior-
// identical body move; scalar-field and secret entry points come from config_detail.

#include "ConfigManager.h"
#include "ConfigManager_Internal.h"

#include "Logger.h"
#include "UiThreadAffinity.h"
#include "NewIssueInheritDefaults.h"
#include "SmatchetDefaults.h"
#include "StringUtil.h"
#include "TextMatchPure.h"
#include "JiraBackendInstancesPure.h"

// Full nlohmann::json is needed here because we (a) define CommentTemplate's friend serializers
// and (b) construct json values in the view-disk helpers and the per-method bodies below. The
// public header (ConfigManager.h) only pulls <nlohmann/json_fwd.hpp> — every consumer pays the
// 75-LOC fwd-decl parse cost instead of the full 30k-LOC json.hpp.
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <initializer_list>
#include <iterator>
#include <mutex>
#include <string>
#include <type_traits>
#include <vector>

using smatchet::config_detail::GetCachedConfigRef;
using smatchet::config_detail::GetCacheMutexRef;
using smatchet::config_detail::GetConfigRmwMutexRef;
using smatchet::config_detail::GetHasCachedConfigRef;
using smatchet::config_detail::SanitizeConfigStringValue;

#if defined(_WIN32) || defined(__ANDROID__)
using smatchet::config_detail::ProtectSecretForConfig;
using smatchet::config_detail::UnprotectSecretFieldFromConfig;
#endif

using smatchet::config_detail::LoadJiraBackendExtras;
using smatchet::config_detail::LoadScalarFields;
using smatchet::config_detail::LoadSecretFields;
using smatchet::config_detail::SecretMigrationFlags;

namespace {

#if defined(SMATCHET_WITH_WHISPER)
// Whisper non-secret fields + the WhisperMaxClipSec clamp. (WhisperApiKey loads in LoadSecretFields.)
void LoadWhisperFields(const nlohmann::json& j, TrackerConfig& cfg) {
    cfg.WhisperEnabled = j.value("whisper_enabled", cfg.WhisperEnabled);
    cfg.WhisperSetupCompleted = j.value("whisper_setup_completed", cfg.WhisperSetupCompleted);
    cfg.WhisperSetupChoice = j.value("whisper_setup_choice", cfg.WhisperSetupChoice);
    cfg.WhisperMode = j.value("whisper_mode", cfg.WhisperMode);
    cfg.WhisperModel = j.value("whisper_model", cfg.WhisperModel);
    cfg.WhisperHotkey = j.value("whisper_hotkey", cfg.WhisperHotkey);
    cfg.WhisperConsentTimestampSec = j.value("whisper_consent_timestamp_sec", cfg.WhisperConsentTimestampSec);
    cfg.WhisperLanguage = j.value("whisper_language", cfg.WhisperLanguage);
    cfg.WhisperTrim = j.value("whisper_trim", cfg.WhisperTrim);
    cfg.WhisperMaxClipSec = j.value("whisper_max_clip_sec", cfg.WhisperMaxClipSec);
    cfg.WhisperAutoSendOnPunctuation = j.value("whisper_auto_send_on_punctuation", cfg.WhisperAutoSendOnPunctuation);
    // Clamp WhisperMaxClipSec into the documented range so a hand-edited config can't drive
    // runaway cloud cost. 0 disables; positive values clamp at 600 s.
    if (cfg.WhisperMaxClipSec < 0) {
        cfg.WhisperMaxClipSec = 0;
    } else if (cfg.WhisperMaxClipSec > 600) {
        cfg.WhisperMaxClipSec = 600;
    }
}
#endif

// Clamps `v` into [lo, hi] in place (a hand-edited value outside the documented band degrades to the nearest
// bound). A lower-only clamp is a plain `if (v < lo) v = lo;` at the call site.
template <typename T, typename Lo, typename Hi> void ClampInPlace(T& v, Lo lo, Hi hi) {
    if (v < lo) {
        v = lo;
    }
    if (v > hi) {
        v = hi;
    }
}

// theme string -> ThemeId. The literal "ImGuiDefaultDark" AND any unknown / future value degrade to the
// fresh-install default.
ThemeId ThemeFromString(const std::string& themeStr) {
    if (themeStr == "ModernDark")
        return ThemeId::ModernDark;
    if (themeStr == "Vs2022Dark")
        return ThemeId::Vs2022Dark;
    if (themeStr == "Vs2022Light")
        return ThemeId::Vs2022Light;
    if (themeStr == "HighContrast")
        return ThemeId::HighContrast;
    if (themeStr == "NortonCommander")
        return ThemeId::NortonCommander;
    if (themeStr == "SmatchetDark")
        return ThemeId::SmatchetDark;
    return ThemeId::ImGuiDefaultDark;
}

// Top-level "limits" object (Config/TunableLimits.h table). Each key loads independently: a missing,
// non-integer, or out-of-range value keeps its default / is clamped, never dropping the siblings.
void LoadLimits(const nlohmann::json& j, TrackerConfig& cfg) {
    const auto it = j.find("limits");
    if (it == j.end() || !it->is_object()) {
        return;
    }
    std::size_t n = 0;
    const smatchet::limits::LimitDescriptor* rows = smatchet::limits::Descriptors(n);
    for (std::size_t i = 0; i < n; ++i) {
        const auto v = it->find(rows[i].key);
        if (v == it->end() || !v->is_number_integer()) {
            continue;
        }
        // An unsigned value above LLONG_MAX would wrap negative and clamp to the minimum.
        const long long raw =
            v->is_number_unsigned() && v->get<unsigned long long>() > static_cast<unsigned long long>(LLONG_MAX)
                ? LLONG_MAX
                : v->get<long long>();
        const long long clamped = (std::max)(static_cast<long long>(rows[i].minValue),
                                             (std::min)(static_cast<long long>(rows[i].maxValue), raw));
        cfg.Limits.*(rows[i].member) = static_cast<int>(clamped);
    }
}

// Numeric clamps: ai_provider_kind, assistant_history_max_rows and the date / window / interval / TTL / log-line
// bands. Each guards against a hand-edited or future-version value (UB on an enum cast, a hammered backend, an
// unbounded SQLite file, a silently empty feed). It also loads the top-level "limits" object (LoadLimits), whose
// per-key clamps follow the same rule.
void ClampScalarFields(const nlohmann::json& j, TrackerConfig& cfg) {
    // Clamp `ai_provider_kind` to the known enum range; a future-version persisted int (e.g. 99)
    // on an older build degrades to OpenAi (0) rather than triggering UB on enum cast.
    {
        const int rawProvider = j.value("ai_provider_kind", cfg.AiProviderKind);
        const int kProviderMin = static_cast<int>(AiProvider::OpenAi);
        const int kProviderMax = static_cast<int>(AiProvider::DeepSeek);
        cfg.AiProviderKind = (rawProvider < kProviderMin || rawProvider > kProviderMax)
                                 ? static_cast<int>(AiProvider::OpenAi)
                                 : rawProvider;
    }
    LoadLimits(j, cfg);
    // Clamp on load — negative / zero would silently disable history; a stray very-large value
    // would let the SQLite file grow without bound. Cap at 100k.
    const int rawMaxRows = j.value("assistant_history_max_rows", cfg.AssistantHistoryMaxRows);
    cfg.AssistantHistoryMaxRows = (rawMaxRows < 1) ? 1 : (rawMaxRows > 100000 ? 100000 : rawMaxRows);

    ClampInPlace(cfg.DateCompactRelativeThresholdDays, 1, 365);

    // User Info window — zero/negative would silently empty the activity feed / VCS lists.
    if (cfg.UserActivityDayWindow < 1) {
        cfg.UserActivityDayWindow = 1;
    }
    if (cfg.MaxUserChanges < 1) {
        cfg.MaxUserChanges = 1;
    }
    // Ticket-change monitor — clamp the poll interval to a sane band. Below 30 s the
    // backend gets hammered; above 1 h the monitor is effectively off.
    ClampInPlace(cfg.TicketChangeMonitorIntervalSec, 30, 3600);
    // Delta reload row-age bound: below 5 minutes every refresh would redownload nearly everything; above a
    // week the parent/link/sprint values copied from other issues are too stale to trust.
    ClampInPlace(cfg.DeltaSyncMaxRowAgeSec, 300, 604800);
    // Lookup lifetimes: below 5 minutes (catalog) / 1 minute (lookups) the cache saves nothing; above 30 days a
    // renamed field, project or component would stay wrong for too long.
    ClampInPlace(cfg.FieldCatalogRefreshTtlSec, 300, 2592000);
    // LookupCacheTtlSec 0 (the default) turns the lifetime off: the project list and components go live on every
    // open, which the offline-first contract (back online -> a live reload) expects.
    if (cfg.LookupCacheTtlSec != 0) {
        ClampInPlace(cfg.LookupCacheTtlSec, 60, 2592000);
    }
    // Quick-create engine-context log tail — zero/negative would silently drop the log
    // section; past 300 lines the description prefill stops being a summary.
    ClampInPlace(cfg.QuickCreateCtxLogLines, 1, 300);
}

// ui_density / panel_position / theme string<->enum, the UI layout mode + mobile-shell prefs, ui_language.
// All optional with defaults; unknown serialized values degrade to the fresh-install default.
void LoadUiEnumFields(const nlohmann::json& j, TrackerConfig& cfg) {
    {
        const std::string densityStr = j.value("ui_density", std::string("Normal"));
        if (densityStr == "Compact")
            cfg.Density = TrackerConfig::UiDensity::Compact;
        else if (densityStr == "Comfortable")
            cfg.Density = TrackerConfig::UiDensity::Comfortable;
        else
            cfg.Density = TrackerConfig::UiDensity::Normal;
    }
    {
        const std::string panelPosStr = j.value("panel_position", std::string("Bottom"));
        cfg.PanelDockSide =
            (panelPosStr == "Right") ? TrackerConfig::PanelPosition::Right : TrackerConfig::PanelPosition::Bottom;
    }
    // Default-string mirrors the construct-time default in TrackerConfig::Theme — fresh installs
    // (no `theme` key) land on ImGuiDefaultDark; existing configs round-trip their persisted value.
    cfg.Theme = ThemeFromString(j.value("theme", std::string("ImGuiDefaultDark")));
    cfg.UiMode = uiModeFromString(j.value("uiMode", std::string("auto")));
    if (j.contains("mobileNav") && j["mobileNav"].is_array()) {
        cfg.MobileNavPages.clear();
        for (const auto& item : j["mobileNav"]) {
            if (item.is_string()) {
                cfg.MobileNavPages.push_back(item.get<std::string>());
            }
        }
    }
    cfg.MobileHomePage = j.value("mobileHome", cfg.MobileHomePage);
    cfg.MobileTouchDensity = mobileTouchDensityFromString(j.value("mobileDensity", std::string("comfortable")));
    // A hand-edited non-string value falls back to Auto instead of throwing past the fields below.
    const auto touchInputIt = j.find("touchInput");
    cfg.TouchInput = (touchInputIt != j.end() && touchInputIt->is_string())
                         ? touchInputModeFromString(touchInputIt->get<std::string>())
                         : TouchInputMode::Auto;
    ConfigManager::SanitizeMobileNav(cfg);
    cfg.UiLanguage = ConfigManager::NormalizeUiLanguageCode(j.value("ui_language", cfg.UiLanguage));
}

// Enum / clamped scalar fields that don't fit the plain-scalar table: the numeric clamps (including the "limits"
// object, loaded by ClampScalarFields), vcs-feed layout, layout-schema clamp, font-size clamp, then the UI enums.
void LoadEnumAndClampedFields(const nlohmann::json& j, TrackerConfig& cfg) {
    ClampScalarFields(j, cfg);
    // Unknown / hand-edited layout values degrade to the fresh-install default.
    if (cfg.VcsFeedLayout != "unified" && cfg.VcsFeedLayout != "separate") {
        cfg.VcsFeedLayout = "unified";
    }

    cfg.LayoutSchemaVersion = j.value("layout_schema_version", 0);
    if (cfg.LayoutSchemaVersion < 0) {
        cfg.LayoutSchemaVersion = 0;
    }
    cfg.FontSizePt = j.value("font_size_pt", cfg.FontSizePt);
    ClampInPlace(cfg.FontSizePt, SmatchetDefaults::kFontSizeMinPt, SmatchetDefaults::kFontSizeMaxPt);
    LoadUiEnumFields(j, cfg);
}

// Trim leading/trailing ASCII space+tab in place (used by the inherit-field-id list parser).
void TrimAsciiSpace(std::string& s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.erase(0, 1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
        s.pop_back();
    }
}

// Parse one "new_issue_inherit_field_ids*" array: trim each entry, drop empties + "summary",
// fall back to the default list when the key is absent or yields an empty result.
void LoadInheritFieldIds(const nlohmann::json& j, const char* key, std::vector<std::string>& out) {
    out = DefaultNewIssueInheritFieldIdsList();
    if (j.contains(key) && j[key].is_array()) {
        out.clear();
        for (const auto& item : j[key]) {
            if (item.is_string()) {
                std::string s = item.get<std::string>();
                TrimAsciiSpace(s);
                if (!s.empty() && s != "summary") {
                    out.push_back(std::move(s));
                }
            }
        }
    }
    if (out.empty()) {
        out = DefaultNewIssueInheritFieldIdsList();
    }
}

// The command ids each keybinding seed / widen migration adds default combos to. The migrations
// below and the collision repair (RepairMigratedChordCollisionsV1) read the same lists, so the repair
// cannot miss a command a migration seeds.
const char* const kMenuShortcutV1Ids[] = {"ui.zoom.in",
                                          "ui.zoom.out",
                                          "ui.zoom.reset",
                                          "ui.open_view",
                                          "grid.clear_selection",
                                          "view.toggle.views_dashboard",
                                          "view.toggle.log",
                                          "view.toggle.backend_audit",
                                          "view.toggle.source_annotate"};
const char* const kMenuShortcutV2Ids[] = {"view.toggle.notifications"};
const char* const kQuickCreateIds[] = {"issue.quick_create.open"};
const char* const kGestureIds[] = {"ui.list.move_up",    "ui.list.move_down", "ui.list.remove",   "ui.splitter.grow",
                                   "ui.splitter.shrink", "view.panel.grow",   "view.panel.shrink"};
const char* const kGridSearchFocusIds[] = {"grid.search.focus"};
const char* const kZoomIds[] = {"ui.zoom.in", "ui.zoom.out", "ui.zoom.reset"};
const char* const kActionKeyIds[] = {"preferences.search.focus", "view.next", "view.previous"};
const char* const kTabKeyIds[] = {"pane.close", "pane.new", "pane.next", "pane.prev", "pane.focus"};
const char* const kGridColumnKeyIds[] = {"grid.column.move_left", "grid.column.move_right", "grid.column.narrow",
                                         "grid.column.widen", "grid.sort.edit"};
const char* const kTableColumnKeyIds[] = {"ui.table.column_grow", "ui.table.column_shrink"};
const char* const kGlobalKeyIds[] = {"view.refresh_active", "issue.new_draft",         "view.save_active",
                                     "view.save_as_new",    "view.dashboard.new_view", "view.dashboard.apply"};

const char* const kShortcutsHelpIds[] = {"app.shortcuts.open"};

struct SeededCommandIds {
    const char* flagKey;
    const char* const* ids;
    std::size_t count;
};

const SeededCommandIds kSeededCommandIds[] = {
    {"migrated_menu_shortcuts_v1", kMenuShortcutV1Ids, std::extent<decltype(kMenuShortcutV1Ids)>::value},
    {"migrated_menu_shortcuts_v2", kMenuShortcutV2Ids, std::extent<decltype(kMenuShortcutV2Ids)>::value},
    {"migrated_quick_create_hotkey_v1", kQuickCreateIds, std::extent<decltype(kQuickCreateIds)>::value},
    {"migrated_gesture_keys_v1", kGestureIds, std::extent<decltype(kGestureIds)>::value},
    {"migrated_grid_search_focus_hotkey_v1", kGridSearchFocusIds, std::extent<decltype(kGridSearchFocusIds)>::value},
    {"migrated_multi_hotkey_zoom_v1", kZoomIds, std::extent<decltype(kZoomIds)>::value},
    {"migrated_multi_hotkey_zoom_v2", kZoomIds, std::extent<decltype(kZoomIds)>::value},
    {"migrated_multi_hotkey_zoom_v3", kZoomIds, std::extent<decltype(kZoomIds)>::value},
    {"migrated_action_keys_v1", kActionKeyIds, std::extent<decltype(kActionKeyIds)>::value},
    {"migrated_tab_keys_v1", kTabKeyIds, std::extent<decltype(kTabKeyIds)>::value},
    {"migrated_grid_column_keys_v1", kGridColumnKeyIds, std::extent<decltype(kGridColumnKeyIds)>::value},
    {"migrated_table_column_keys_v1", kTableColumnKeyIds, std::extent<decltype(kTableColumnKeyIds)>::value},
    {"migrated_global_keys_v1", kGlobalKeyIds, std::extent<decltype(kGlobalKeyIds)>::value},
    {"migrated_shortcuts_help_v1", kShortcutsHelpIds, std::extent<decltype(kShortcutsHelpIds)>::value},
};

bool IsSeededId(const char* const* ids, std::size_t count, const std::string& commandId) {
    for (std::size_t i = 0; i < count; ++i) {
        if (commandId == ids[i]) {
            return true;
        }
    }
    return false;
}

// One-shot migration: fold the legacy BugReportHotkey / BugReportHotkeyEnabled pair into the
// keybinding registry ("app.bug_report.open"). The registry became authoritative for the
// bug-report shortcut when it became rebindable, but Defaults() seeded "Ctrl+Shift+B" regardless of
// a user's customized / disabled BugReportHotkey — fold it once so that customization survives.
// Runs after the keybindings load (cfg.Keybindings populated) and after LoadScalarFields
// (cfg.BugReportHotkey* populated). SetBindingHotkey upserts the "{}" binding in place.
void MigrateBugReportHotkeyToKeybindings(const nlohmann::json& j, TrackerConfig& cfg) {
    cfg.MigratedBugReportHotkeyV1 = j.value("migrated_bugreport_hotkey_v1", false);
    if (cfg.MigratedBugReportHotkeyV1) {
        return;
    }
    // Only fold the legacy pair forward when it actually diverged from the seeded default. A fresh
    // profile (no config file) skips this migration entirely — LoadListFields runs only when the
    // loaded JSON is non-empty (LoadImpl marks the flag applied for that case, see
    // MarkKeybindingMigrationsAppliedForFreshProfile). A non-empty config can still lack the flag, and a
    // user who rebinds "app.bug_report.open" via the editor and saves would, on the NEXT load, have that
    // customization clobbered here by the default legacy hotkey. Guarding on legacy-customized
    // keeps the rebind intact while still carrying a genuinely customized / disabled legacy hotkey
    // forward exactly once. ("Ctrl+Shift+B" mirrors the BugReportHotkey default in ConfigManager.h
    // and the app.bug_report.open seed in KeybindingsConfig::Defaults().)
    const bool legacyCustomized = cfg.BugReportHotkey != "Ctrl+Shift+B" || !cfg.BugReportHotkeyEnabled;
    if (legacyCustomized) {
        cfg.Keybindings.SetBindingHotkey("app.bug_report.open", "{}", cfg.BugReportHotkey);
        if (!cfg.BugReportHotkeyEnabled) {
            const int idx = cfg.Keybindings.FindBindingIndex("app.bug_report.open", "{}");
            if (idx >= 0) {
                cfg.Keybindings.Bindings[static_cast<std::size_t>(idx)].Enabled = false;
            }
        }
    }
    cfg.MigratedBugReportHotkeyV1 = true;
}

// Index of the first ENABLED binding that already holds `hotkey`, or -1. A disabled row dispatches
// nothing, so it does not hold the chord (the editor's conflict check applies the same rule). Exact
// spec compare: config stores the canonical StringifyImGuiHotkey spelling (the HasHotkey contract).
// ImGui-free on purpose: this TU links into the TSan, Lua and fuzz rigs, which do not carry
// Ui/ImGuiHotkey.cpp.
int FindEnabledBindingHoldingHotkey(const KeybindingsConfig& kb, const std::string& hotkey) {
    for (std::size_t i = 0; i < kb.Bindings.size(); ++i) {
        if (kb.Bindings[i].Enabled && kb.Bindings[i].HasHotkey(hotkey)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

// Appends to `row` each combo of `combos` that it does not already hold, except a combo an enabled
// binding in `kb` already holds: dispatch fires every enabled binding that matches a key press, so
// that combo would run both commands. Skipped combos are logged against `flag`. `row` may be an
// element of kb.Bindings (the zoom widenings): its own combos are skipped before the lookup, and
// only row.Hotkeys grows, never kb.Bindings. Returns the number of combos appended.
int AppendDefaultCombosNotHeld(const KeybindingsConfig& kb, Keybinding& row, const std::vector<std::string>& combos,
                               const char* flag) {
    int appended = 0;
    for (const std::string& hotkey : combos) {
        if (row.HasHotkey(hotkey)) {
            continue;
        }
        const int held = FindEnabledBindingHoldingHotkey(kb, hotkey);
        if (held >= 0) {
            LOG_INFO("ConfigManager: not seeding %s for \"%s\": the chord is already bound to \"%s\" (%s)",
                     hotkey.c_str(), row.CommandId.c_str(),
                     kb.Bindings[static_cast<std::size_t>(held)].CommandId.c_str(), flag);
            continue;
        }
        if (row.AddHotkey(hotkey)) {
            ++appended;
        }
    }
    return appended;
}

// Seeds a copy of the default row `def` into `kb`, keeping only the combos no enabled binding already
// holds. Adds nothing when every combo is taken. Returns true when a row was added.
bool SeedDefaultRowSkippingHeldChords(KeybindingsConfig& kb, const Keybinding& def, const char* flag) {
    Keybinding row = def;
    row.Hotkeys.clear();
    if (AppendDefaultCombosNotHeld(kb, row, def.Hotkeys, flag) == 0) {
        return false;
    }
    kb.Bindings.push_back(row);
    return true;
}

// One-shot migration: seed the menu-bar shortcut keybindings introduced with the
// menu-shortcuts-fix work (Zoom In/Out/Reset, open-view, clear-selection, and the new view
// reveals). from_json REPLACES (does not merge) the binding table, so a config saved by an older
// build keeps only the bindings it knew about — an upgrading user would never receive these new
// defaults (the marquee "Zoom In doesn't work" symptom). Seed each new default exactly once
// (guarded by migrated_menu_shortcuts_v1), and only when the loaded config has no binding for that
// exact (command id, args) identity — so a user who already bound the command to their own key in
// this build keeps it, and a re-run never resurrects a binding the user later cleared. A default
// combo an enabled binding for another command already holds is not seeded, and a seeded row left
// with no combo is not added (SeedDefaultRowSkippingHeldChords). A fresh profile takes
// KeybindingsConfig::Defaults() wholesale (the else-branch below) and records the flag on first
// save, so the seed is a no-op for new users.
void MigrateMenuShortcutKeybindingsV1(const nlohmann::json& j, TrackerConfig& cfg) {
    cfg.MigratedMenuShortcutsV1 = j.value("migrated_menu_shortcuts_v1", false);
    if (cfg.MigratedMenuShortcutsV1) {
        return;
    }
    const KeybindingsConfig defaults = KeybindingsConfig::Defaults();
    int seeded = 0;
    for (const Keybinding& def : defaults.Bindings) {
        const bool isNew =
            IsSeededId(kMenuShortcutV1Ids, std::extent<decltype(kMenuShortcutV1Ids)>::value, def.CommandId);
        if (isNew && cfg.Keybindings.FindBindingIndex(def.CommandId, def.ArgsJson) < 0 &&
            SeedDefaultRowSkippingHeldChords(cfg.Keybindings, def, "migrated_menu_shortcuts_v1")) {
            ++seeded;
        }
    }
    if (seeded > 0) {
        LOG_INFO("ConfigManager: seeded %d new menu-shortcut keybinding(s) into an existing config "
                 "(migrated_menu_shortcuts_v1)",
                 seeded);
    }
    cfg.MigratedMenuShortcutsV1 = true;
}

// V2 of the same seed pattern: the Notifications reveal binding, added when the bare
// `notifications` command id was renamed to `view.toggle.notifications`. Same
// once-per-config, skip-if-the-identity-already-bound contract as V1, plus a rename
// pass: a user-made binding saved under the legacy bare id is renamed IN PLACE
// (hotkey / args / enabled / order preserved) so it keeps its identity under the
// canonical id and the seed below cannot add a conflicting duplicate next to it. Like V1,
// the seed skips a default combo an enabled binding for another command already holds.
void MigrateMenuShortcutKeybindingsV2(const nlohmann::json& j, TrackerConfig& cfg) {
    cfg.MigratedMenuShortcutsV2 = j.value("migrated_menu_shortcuts_v2", false);
    if (cfg.MigratedMenuShortcutsV2) {
        return;
    }
    int renamed = 0;
    for (std::size_t i = 0; i < cfg.Keybindings.Bindings.size(); ++i) {
        if (cfg.Keybindings.Bindings[i].CommandId == "notifications") {
            cfg.Keybindings.Bindings[i].CommandId = "view.toggle.notifications";
            ++renamed;
        }
    }
    const KeybindingsConfig defaults = KeybindingsConfig::Defaults();
    int seeded = 0;
    for (const Keybinding& def : defaults.Bindings) {
        if (def.CommandId == "view.toggle.notifications" &&
            cfg.Keybindings.FindBindingIndex(def.CommandId, def.ArgsJson) < 0 &&
            SeedDefaultRowSkippingHeldChords(cfg.Keybindings, def, "migrated_menu_shortcuts_v2")) {
            ++seeded;
        }
    }
    if (renamed > 0 || seeded > 0) {
        LOG_INFO("ConfigManager: menu-shortcut migration v2 — renamed %d legacy notification binding(s), "
                 "seeded %d default(s) (migrated_menu_shortcuts_v2)",
                 renamed, seeded);
    }
    cfg.MigratedMenuShortcutsV2 = true;
}

// One-shot migration: seed the quick-create issue binding ("issue.quick_create.open",
// Ctrl+Shift+T) into a config saved before the popup existed. Same replace-not-merge
// rationale as MigrateMenuShortcutKeybindingsV1; the guard on FindBindingIndex keeps a
// user's own binding (or a deliberate later removal) authoritative after the seed. The row is
// copied from Defaults(), and it is not added while an enabled binding for another command
// already holds Ctrl+Shift+T.
void MigrateQuickCreateKeybindingV1(const nlohmann::json& j, TrackerConfig& cfg) {
    cfg.MigratedQuickCreateHotkeyV1 = j.value("migrated_quick_create_hotkey_v1", false);
    if (cfg.MigratedQuickCreateHotkeyV1) {
        return;
    }
    const KeybindingsConfig defaults = KeybindingsConfig::Defaults();
    const int di = defaults.FindBindingIndex("issue.quick_create.open", "{}");
    if (di >= 0 && cfg.Keybindings.FindBindingIndex("issue.quick_create.open", "{}") < 0 &&
        SeedDefaultRowSkippingHeldChords(cfg.Keybindings, defaults.Bindings[static_cast<std::size_t>(di)],
                                         "migrated_quick_create_hotkey_v1")) {
        LOG_INFO("ConfigManager: seeded the quick-create issue keybinding into an existing config "
                 "(migrated_quick_create_hotkey_v1)");
    }
    cfg.MigratedQuickCreateHotkeyV1 = true;
}

// One-shot migration: seed the gesture-key bindings (docs/plans/input-ux-w2-gesture-keys.md) into a config
// saved before they existed. Same replace-not-merge rationale and the same guard as
// MigrateMenuShortcutKeybindingsV1: a (command id, args) identity the config already binds is left as the
// user set it, and the flag keeps a binding the user clears after the seed from coming back. A default
// combo an enabled binding for another command already holds is not seeded, and a row left with no combo
// is not added.
void MigrateGestureKeybindingsV1(const nlohmann::json& j, TrackerConfig& cfg) {
    cfg.MigratedGestureKeysV1 = j.value("migrated_gesture_keys_v1", false);
    if (cfg.MigratedGestureKeysV1) {
        return;
    }
    const KeybindingsConfig defaults = KeybindingsConfig::Defaults();
    int seeded = 0;
    for (const Keybinding& def : defaults.Bindings) {
        const bool isGesture = IsSeededId(kGestureIds, std::extent<decltype(kGestureIds)>::value, def.CommandId);
        if (isGesture && cfg.Keybindings.FindBindingIndex(def.CommandId, def.ArgsJson) < 0 &&
            SeedDefaultRowSkippingHeldChords(cfg.Keybindings, def, "migrated_gesture_keys_v1")) {
            ++seeded;
        }
    }
    if (seeded > 0) {
        LOG_INFO("ConfigManager: seeded %d gesture-key binding(s) into an existing config (migrated_gesture_keys_v1)",
                 seeded);
    }
    cfg.MigratedGestureKeysV1 = true;
}

// One-shot migration: seed the grid search focus binding ("grid.search.focus", Ctrl+F and /)
// into a config saved before the command existed, for the same replace-not-merge reason as the
// menu shortcut migration. The row is copied from the defaults table (Ctrl+F and /), less any
// combo an enabled binding for another command already holds; a row left with no combo is not
// added, and a binding the user already gave the command is kept as it is.
void MigrateGridSearchFocusKeybindingV1(const nlohmann::json& j, TrackerConfig& cfg) {
    cfg.MigratedGridSearchFocusHotkeyV1 = j.value("migrated_grid_search_focus_hotkey_v1", false);
    if (cfg.MigratedGridSearchFocusHotkeyV1) {
        return;
    }
    const KeybindingsConfig defaults = KeybindingsConfig::Defaults();
    const int di = defaults.FindBindingIndex("grid.search.focus", "{}");
    if (di >= 0 && cfg.Keybindings.FindBindingIndex("grid.search.focus", "{}") < 0 &&
        SeedDefaultRowSkippingHeldChords(cfg.Keybindings, defaults.Bindings[static_cast<std::size_t>(di)],
                                         "migrated_grid_search_focus_hotkey_v1")) {
        LOG_INFO("ConfigManager: seeded the grid search focus keybinding into an existing config "
                 "(migrated_grid_search_focus_hotkey_v1)");
    }
    cfg.MigratedGridSearchFocusHotkeyV1 = true;
}

// One-shot migration: widen the zoom bindings from their single legacy combo to the
// full alias set (Ctrl+= / Ctrl+Shift+= / Ctrl+NumAdd, etc). Needed for the same
// replace-not-merge reason as the migrations above — from_json REPLACES the binding
// table, so a config saved by a single-combo build keeps one combo per action and
// would never see the new alternatives.
//
// Two deliberate divergences from MigrateMenuShortcutKeybindingsV1:
//   (a) a row is widened ONLY while its combo set is still exactly the legacy default.
//       A user who rebound or cleared Zoom In keeps their choice; they opt in through
//       "Reset all to defaults". The flag is what makes a re-run a no-op: a row whose aliases
//       were all held by other commands still holds only its legacy combo after one run, and
//       a re-run would widen it if those commands have let the chords go since.
//   (b) a MISSING row stays missing. V1 already seeded these rows, so absent here means
//       the user deleted it; resurrecting it would undo that.
// Every zoom widening (V1, V2, V3) appends through AppendDefaultCombosNotHeld, so an alias an
// enabled binding for another command already holds is not added.
void MigrateZoomHotkeyAliasesV1(const nlohmann::json& j, TrackerConfig& cfg) {
    cfg.MigratedMultiHotkeyZoomV1 = j.value("migrated_multi_hotkey_zoom_v1", false);
    if (cfg.MigratedMultiHotkeyZoomV1) {
        return;
    }
    struct ZoomAlias {
        const char* commandId;
        const char* legacy;
    };
    static const ZoomAlias kZoom[] = {
        {"ui.zoom.in", "Ctrl+="},
        {"ui.zoom.out", "Ctrl+-"},
        {"ui.zoom.reset", "Ctrl+0"},
    };
    const KeybindingsConfig defaults = KeybindingsConfig::Defaults();
    int widened = 0;
    for (const ZoomAlias& z : kZoom) {
        const int idx = cfg.Keybindings.FindBindingIndex(z.commandId, "{}");
        const int di = defaults.FindBindingIndex(z.commandId, "{}");
        if (idx < 0 || di < 0) {
            continue;
        }
        Keybinding& row = cfg.Keybindings.Bindings[static_cast<std::size_t>(idx)];
        if (row.Hotkeys.size() != 1U || row.Hotkeys[0] != z.legacy) {
            continue; // customised or cleared — leave the user's choice alone
        }
        if (AppendDefaultCombosNotHeld(cfg.Keybindings, row, defaults.Bindings[static_cast<std::size_t>(di)].Hotkeys,
                                       "migrated_multi_hotkey_zoom_v1") > 0) {
            ++widened;
        }
    }
    if (widened > 0) {
        LOG_INFO("ConfigManager: widened %d zoom keybinding(s) to their alias sets "
                 "(migrated_multi_hotkey_zoom_v1)",
                 widened);
    }
    cfg.MigratedMultiHotkeyZoomV1 = true;
}

// One-shot migration: widen zoom bindings with Ctrl+MouseWheelUp/Down. Same
// replace-not-merge rationale as V1 — a config saved before the wheel aliases
// would otherwise keep the pre-wheel set forever.
//
// Widen ONLY while the combo set is exactly the post-V1 (pre-wheel) default, so a
// user who rebound or cleared Zoom keeps their choice. Missing rows stay missing.
void MigrateZoomHotkeyAliasesV2(const nlohmann::json& j, TrackerConfig& cfg) {
    cfg.MigratedMultiHotkeyZoomV2 = j.value("migrated_multi_hotkey_zoom_v2", false);
    if (cfg.MigratedMultiHotkeyZoomV2) {
        return;
    }
    struct ZoomPreWheel {
        const char* commandId;
        const char* const* preWheel;
        std::size_t preWheelCount;
    };
    static const char* const kZoomInPre[] = {"Ctrl+=", "Ctrl+Shift+=", "Ctrl+NumAdd"};
    static const char* const kZoomOutPre[] = {"Ctrl+-", "Ctrl+NumSubtract"};
    static const ZoomPreWheel kZoom[] = {
        {"ui.zoom.in", kZoomInPre, sizeof(kZoomInPre) / sizeof(kZoomInPre[0])},
        {"ui.zoom.out", kZoomOutPre, sizeof(kZoomOutPre) / sizeof(kZoomOutPre[0])},
    };
    const KeybindingsConfig defaults = KeybindingsConfig::Defaults();
    int widened = 0;
    for (const ZoomPreWheel& z : kZoom) {
        const int idx = cfg.Keybindings.FindBindingIndex(z.commandId, "{}");
        const int di = defaults.FindBindingIndex(z.commandId, "{}");
        if (idx < 0 || di < 0) {
            continue;
        }
        Keybinding& row = cfg.Keybindings.Bindings[static_cast<std::size_t>(idx)];
        if (row.Hotkeys.size() != z.preWheelCount) {
            continue;
        }
        bool exact = true;
        for (std::size_t i = 0; i < z.preWheelCount; ++i) {
            if (row.Hotkeys[i] != z.preWheel[i]) {
                exact = false;
                break;
            }
        }
        if (!exact) {
            continue; // customised or cleared — leave the user's choice alone
        }
        if (AppendDefaultCombosNotHeld(cfg.Keybindings, row, defaults.Bindings[static_cast<std::size_t>(di)].Hotkeys,
                                       "migrated_multi_hotkey_zoom_v2") > 0) {
            ++widened;
        }
    }
    if (widened > 0) {
        LOG_INFO("ConfigManager: widened %d zoom keybinding(s) with mouse-wheel aliases "
                 "(migrated_multi_hotkey_zoom_v2)",
                 widened);
    }
    cfg.MigratedMultiHotkeyZoomV2 = true;
}

// One-shot migration: bring default-family zoom rows up to the current Defaults()
// alias set by appending any missing combos.
//
// Why V2 is not enough (#2276): it widens ONLY an exact match of the pre-wheel
// default snapshot (zoom-in: three keyboard aliases; zoom-out: two). A common
// on-disk shape is just the legacy primary for each action, which is not an
// exact match, so V2 skips. It still marks migrated_multi_hotkey_zoom_v2 done,
// so those rows never retry and never get the mouse-wheel aliases. Fresh
// configs are fine (Defaults() already has wheel); existing partial-default
// configs are not.
//
// V3 retries once for a row that holds only the legacy primary (the first combo
// in Defaults()). It does not touch any other subset of the shipped set: V2 runs
// first and widens the exact pre-wheel snapshot, so a row with several default
// aliases but not all of them is one the user trimmed on purpose (dropping the
// wheel combo because it clashes with scroll, say), or one an earlier migration
// trimmed because another command holds the missing chords. Custom keys,
// empty/cleared rows, and missing rows also stay untouched.
void MigrateZoomHotkeyAliasesV3(const nlohmann::json& j, TrackerConfig& cfg) {
    cfg.MigratedMultiHotkeyZoomV3 = j.value("migrated_multi_hotkey_zoom_v3", false);
    if (cfg.MigratedMultiHotkeyZoomV3) {
        return;
    }
    const KeybindingsConfig defaults = KeybindingsConfig::Defaults();
    int appended = 0;
    for (const char* commandId : kZoomIds) {
        const int idx = cfg.Keybindings.FindBindingIndex(commandId, "{}");
        const int di = defaults.FindBindingIndex(commandId, "{}");
        if (idx < 0 || di < 0) {
            continue;
        }
        Keybinding& row = cfg.Keybindings.Bindings[static_cast<std::size_t>(idx)];
        const Keybinding& def = defaults.Bindings[static_cast<std::size_t>(di)];
        // Cleared on purpose — do not resurrect the full default set into an empty row.
        if (row.Hotkeys.empty()) {
            continue;
        }
        if (def.Hotkeys.empty() || row.Hotkeys.size() != 1 || row.Hotkeys[0] != def.Hotkeys[0]) {
            continue; // customised or trimmed — leave the user's choice alone
        }
        appended += AppendDefaultCombosNotHeld(cfg.Keybindings, row, def.Hotkeys, "migrated_multi_hotkey_zoom_v3");
    }
    if (appended > 0) {
        LOG_INFO("ConfigManager: appended %d missing default zoom alias(es) "
                 "(migrated_multi_hotkey_zoom_v3)",
                 appended);
    }
    cfg.MigratedMultiHotkeyZoomV3 = true;
}

// One-shot migration: seed the primary-action bindings the input UX audit added (§ 4.4:
// preferences.search.focus, view.next, view.previous) into a config saved before those commands
// existed. Same replace-not-merge rationale as MigrateMenuShortcutKeybindingsV1. Each row is copied
// from Defaults() through SeedDefaultRowSkippingHeldChords, and a command the user already bound
// keeps the user's binding. A default combo that an enabled binding for another command already
// holds is not seeded, and a row left with no combo is not added; the user can still give the
// command a key from the editor's 'Add shortcut for a command...' list.
void MigrateActionKeysV1(const nlohmann::json& j, TrackerConfig& cfg) {
    cfg.MigratedActionKeysV1 = j.value("migrated_action_keys_v1", false);
    if (cfg.MigratedActionKeysV1) {
        return;
    }
    const KeybindingsConfig defaults = KeybindingsConfig::Defaults();
    int seeded = 0;
    for (const char* commandId : kActionKeyIds) {
        const int di = defaults.FindBindingIndex(commandId, "{}");
        if (di < 0 || cfg.Keybindings.FindBindingIndex(commandId, "{}") >= 0) {
            continue;
        }
        if (SeedDefaultRowSkippingHeldChords(cfg.Keybindings, defaults.Bindings[static_cast<std::size_t>(di)],
                                             "migrated_action_keys_v1")) {
            ++seeded;
        }
    }
    if (seeded > 0) {
        LOG_INFO("ConfigManager: seeded %d primary-action keybinding(s) into an existing config "
                 "(migrated_action_keys_v1)",
                 seeded);
    }
    cfg.MigratedActionKeysV1 = true;
}

// One-shot migration: seed the tab keys (Ctrl+W / Ctrl+F4 close, Ctrl+T new, Ctrl+Tab and Ctrl+Shift+Tab
// next and previous, Ctrl+1..9 focus by position; INPUT_UX_AUDIT.md #143-#145) into a config saved before
// they existed. Same replace-not-merge rationale as MigrateActionKeysV1, but keyed on (command id, args)
// because the nine pane.focus rows differ only in their args. A row the user already bound keeps the
// user's binding, a default combo another enabled binding holds is not seeded, and a row left with no
// combo is not added.
void MigrateTabKeysV1(const nlohmann::json& j, TrackerConfig& cfg) {
    cfg.MigratedTabKeysV1 = j.value("migrated_tab_keys_v1", false);
    if (cfg.MigratedTabKeysV1) {
        return;
    }
    const KeybindingsConfig defaults = KeybindingsConfig::Defaults();
    int seeded = 0;
    for (const Keybinding& def : defaults.Bindings) {
        if (IsSeededId(kTabKeyIds, std::extent<decltype(kTabKeyIds)>::value, def.CommandId) &&
            cfg.Keybindings.FindBindingIndex(def.CommandId, def.ArgsJson) < 0 &&
            SeedDefaultRowSkippingHeldChords(cfg.Keybindings, def, "migrated_tab_keys_v1")) {
            ++seeded;
        }
    }
    if (seeded > 0) {
        LOG_INFO("ConfigManager: seeded %d tab keybinding(s) into an existing config (migrated_tab_keys_v1)", seeded);
    }
    cfg.MigratedTabKeysV1 = true;
}

// Seeds the "{}" default of each command in `ids` that the config has no row for, skipping chords an enabled
// binding already holds (the MigrateActionKeysV1 rules).
template <std::size_t N>
void SeedMissingDefaultRows(TrackerConfig& cfg, const char* const (&ids)[N], const char* flag) {
    const KeybindingsConfig defaults = KeybindingsConfig::Defaults();
    int seeded = 0;
    for (const char* commandId : ids) {
        const int di = defaults.FindBindingIndex(commandId, "{}");
        if (di < 0 || cfg.Keybindings.FindBindingIndex(commandId, "{}") >= 0) {
            continue;
        }
        if (SeedDefaultRowSkippingHeldChords(cfg.Keybindings, defaults.Bindings[static_cast<std::size_t>(di)], flag)) {
            ++seeded;
        }
    }
    if (seeded > 0) {
        LOG_INFO("ConfigManager: seeded %d keybinding(s) into an existing config (%s)", seeded, flag);
    }
}

// One-shot migration: seed the grid column and sort-rule keys into a config saved before those commands
// existed, under the same rules as MigrateActionKeysV1.
void MigrateGridColumnKeysV1(const nlohmann::json& j, TrackerConfig& cfg) {
    if (!j.value("migrated_grid_column_keys_v1", false)) {
        SeedMissingDefaultRows(cfg, kGridColumnKeyIds, "migrated_grid_column_keys_v1");
    }
    cfg.MigratedGridColumnKeysV1 = true;
}

// One-shot migration: the same for the read-only tables' column keys.
void MigrateTableColumnKeysV1(const nlohmann::json& j, TrackerConfig& cfg) {
    if (!j.value("migrated_table_column_keys_v1", false)) {
        SeedMissingDefaultRows(cfg, kTableColumnKeyIds, "migrated_table_column_keys_v1");
    }
    cfg.MigratedTableColumnKeysV1 = true;
}

// One-shot migration: seed the Keyboard Shortcuts keys (F1 and ?, INPUT_UX_AUDIT.md #158) into a config saved before
// app.shortcuts.open existed, under the same rules as MigrateActionKeysV1.
void MigrateShortcutsHelpV1(const nlohmann::json& j, TrackerConfig& cfg) {
    cfg.MigratedShortcutsHelpV1 = j.value("migrated_shortcuts_help_v1", false);
    if (cfg.MigratedShortcutsHelpV1) {
        return;
    }
    const KeybindingsConfig defaults = KeybindingsConfig::Defaults();
    const int di = defaults.FindBindingIndex("app.shortcuts.open", "{}");
    if (di >= 0 && cfg.Keybindings.FindBindingIndex("app.shortcuts.open", "{}") < 0 &&
        SeedDefaultRowSkippingHeldChords(cfg.Keybindings, defaults.Bindings[static_cast<std::size_t>(di)],
                                         "migrated_shortcuts_help_v1")) {
        LOG_INFO(
            "ConfigManager: seeded the Keyboard Shortcuts key into an existing config (migrated_shortcuts_help_v1)");
    }
    cfg.MigratedShortcutsHelpV1 = true;
}

// True when `row` is the row a build shipped and the user never touched: enabled, and holding exactly `only`.
bool RowIsShippedDefault(const Keybinding& row, const char* only) {
    return row.Enabled && row.Hotkeys.size() == 1U && row.Hotkeys[0] == only;
}

// One-shot migration: the app-wide action keys (INPUT_UX_AUDIT.md #147-#151, #157). Rows are matched by
// (command id, args): view.refresh_active has two, told apart by their args. Three steps, each leaving a row
// the user changed alone:
//  1. Seed the rows Defaults() adds, like MigrateTabKeysV1: a command the user already bound keeps the
//     user's binding, a default combo another enabled binding holds is not seeded, and a row left with no
//     combo is not added.
//  2. Ctrl+K joins the command-palette row only while that row holds exactly the shipped Ctrl+Shift+P.
//  3. The ui.open_view row is erased only while it is the shipped enabled Ctrl+Shift+V: that chord is
//     "paste as plain text" now, and a row the user rebound, disabled or extended keeps its own keys.
void MigrateGlobalKeysV1(const nlohmann::json& j, TrackerConfig& cfg) {
    cfg.MigratedGlobalKeysV1 = j.value("migrated_global_keys_v1", false);
    if (cfg.MigratedGlobalKeysV1) {
        return;
    }
    const KeybindingsConfig defaults = KeybindingsConfig::Defaults();
    int changed = 0;
    for (const Keybinding& def : defaults.Bindings) {
        if (IsSeededId(kGlobalKeyIds, std::extent<decltype(kGlobalKeyIds)>::value, def.CommandId) &&
            cfg.Keybindings.FindBindingIndex(def.CommandId, def.ArgsJson) < 0 &&
            SeedDefaultRowSkippingHeldChords(cfg.Keybindings, def, "migrated_global_keys_v1")) {
            ++changed;
        }
    }
    const int pi = cfg.Keybindings.FindBindingIndex("ui.command_palette", "{}");
    const int pd = defaults.FindBindingIndex("ui.command_palette", "{}");
    if (pi >= 0 && pd >= 0 &&
        RowIsShippedDefault(cfg.Keybindings.Bindings[static_cast<std::size_t>(pi)], "Ctrl+Shift+P") &&
        AppendDefaultCombosNotHeld(cfg.Keybindings, cfg.Keybindings.Bindings[static_cast<std::size_t>(pi)],
                                   defaults.Bindings[static_cast<std::size_t>(pd)].Hotkeys,
                                   "migrated_global_keys_v1") > 0) {
        ++changed;
    }
    const int oi = cfg.Keybindings.FindBindingIndex("ui.open_view", "{}");
    if (oi >= 0 && RowIsShippedDefault(cfg.Keybindings.Bindings[static_cast<std::size_t>(oi)], "Ctrl+Shift+V")) {
        cfg.Keybindings.Bindings.erase(cfg.Keybindings.Bindings.begin() + oi);
        ++changed;
    }
    if (changed > 0) {
        LOG_INFO("ConfigManager: applied %d app-wide action key change(s) to an existing config "
                 "(migrated_global_keys_v1)",
                 changed);
    }
    cfg.MigratedGlobalKeysV1 = true;
}

// A profile with no config JSON starts from TrackerConfig's own defaults, which already hold every row
// and alias the one-shot keybinding migrations above would add. Those migrations run in LoadListFields,
// and LoadImpl reaches it only for a non-empty JSON, so without this pass their flags are first saved as
// false and the next launch (which now has a file) re-seeds a row the user cleared in the first session.
// Marking them applied makes a fresh profile behave like an upgraded one after the migrations ran.
// MigratedInheritIssueTypeV1 is left alone: that migration edits list data, not keybinding rows.
void MarkKeybindingMigrationsAppliedForFreshProfile(TrackerConfig& cfg) {
    cfg.MigratedBugReportHotkeyV1 = true;
    cfg.MigratedMenuShortcutsV1 = true;
    cfg.MigratedMenuShortcutsV2 = true;
    cfg.MigratedQuickCreateHotkeyV1 = true;
    cfg.MigratedGestureKeysV1 = true;
    cfg.MigratedGridSearchFocusHotkeyV1 = true;
    cfg.MigratedMultiHotkeyZoomV1 = true;
    cfg.MigratedMultiHotkeyZoomV2 = true;
    cfg.MigratedMultiHotkeyZoomV3 = true;
    cfg.MigratedActionKeysV1 = true;
    cfg.MigratedTabKeysV1 = true;
    cfg.MigratedGridColumnKeysV1 = true;
    cfg.MigratedTableColumnKeysV1 = true;
    cfg.MigratedGlobalKeysV1 = true;
    cfg.MigratedShortcutsHelpV1 = true;
    // Nothing ran before these flags, so there is no collision for RepairMigratedChordCollisionsV1 to undo.
    cfg.RepairedMigratedChordCollisionsV1 = true;
}

// One-time repair (repaired_migrated_chord_collisions_v1) for configs that ran the seed / widen
// migrations above before they skipped a chord another command already held: such a config can hold
// one chord on two enabled commands, and dispatch fires both. For the command ids of every flag that
// was ALREADY true on disk, RepairSeededChordCollisions takes a seeded default chord off the seeded
// row when another command holds it as a non-default (user) chord, and erases a row it leaves with no
// combo. Each removal is logged; there is no UI notice.
// The gate must read the flags from `j` (what an earlier build ran), never cfg.Migrated*: the
// migrations above set those true on this load. Running after them is deliberate: a row they seed on
// this load skips held chords so it cannot collide, and a same-load bug-report fold that lands on an
// earlier seed is still caught. Scope: a profile created on a build that has this repair is never
// repaired. Its first load skips LoadListFields (empty JSON), and
// MarkKeybindingMigrationsAppliedForFreshProfile marks this repair applied along with the migrations.
// Like every migration flag here, the repaired flag persists only when the config is next saved.
// Until then each load runs the repair again on the same on-disk table and gets the same result.
void RepairMigratedChordCollisionsV1(const nlohmann::json& j, TrackerConfig& cfg) {
    cfg.RepairedMigratedChordCollisionsV1 = j.value("repaired_migrated_chord_collisions_v1", false);
    if (cfg.RepairedMigratedChordCollisionsV1) {
        return;
    }
    std::vector<std::string> eligible;
    for (const SeededCommandIds& seeded : kSeededCommandIds) {
        if (!j.value(seeded.flagKey, false)) {
            continue;
        }
        for (std::size_t i = 0; i < seeded.count; ++i) {
            if (std::find(eligible.begin(), eligible.end(), seeded.ids[i]) == eligible.end()) {
                eligible.push_back(seeded.ids[i]);
            }
        }
    }
    if (!eligible.empty()) {
        std::vector<KeybindingChordRemoval> removals;
        RepairSeededChordCollisions(cfg.Keybindings, KeybindingsConfig::Defaults(), eligible, &removals);
        for (const KeybindingChordRemoval& r : removals) {
            LOG_INFO("ConfigManager: removed %s from \"%s\" %s: \"%s\" also holds it%s "
                     "(repaired_migrated_chord_collisions_v1)",
                     r.Hotkey.c_str(), r.CommandId.c_str(), r.ArgsJson.c_str(), r.HolderCommandId.c_str(),
                     r.RowErased ? "; the row had no other shortcut and was removed" : "");
        }
    }
    cfg.RepairedMigratedChordCollisionsV1 = true;
}

// First-run Lua script consent gate. Hand-parsed (path + sha-256 objects) so the pure
// LuaScriptConsent.h stays nlohmann-free. Malformed entries are skipped, not fatal.
void LoadLuaConsentFields(const nlohmann::json& j, TrackerConfig& cfg) {
    cfg.LuaScriptConsentInitialized = j.value("lua_script_consent_initialized", cfg.LuaScriptConsentInitialized);
    cfg.LuaScriptConsentEnforced = j.value("lua_script_consent_enforced", cfg.LuaScriptConsentEnforced);
    if (j.contains("approved_lua_scripts") && j["approved_lua_scripts"].is_array()) {
        cfg.ApprovedLuaScripts.clear();
        for (const auto& item : j["approved_lua_scripts"]) {
            if (!item.is_object()) {
                continue;
            }
            smatchet::lua_consent::LuaScriptApproval a;
            a.Path = item.value("path", std::string());
            a.Sha256 = item.value("sha256", std::string());
            if (!a.Path.empty() && !a.Sha256.empty()) {
                cfg.ApprovedLuaScripts.push_back(a);
            }
        }
    }
}

// Loads one comment-template list. An array replaces the defaults, skipping malformed entries, and an empty array
// stays empty. An absent key, or one that is not an array, gives the defaults.
void LoadTemplateList(const nlohmann::json& j, const char* key, std::vector<CommentTemplate>& out,
                      std::vector<CommentTemplate> (*defaults)()) {
    const auto it = j.find(key);
    if (it == j.end() || !it->is_array()) {
        out = defaults();
        return;
    }
    out.clear();
    for (const auto& item : *it) {
        try {
            out.push_back(item.get<CommentTemplate>());
        } catch (...) { // catch-all-ok: skip malformed template entry
        }
    }
}

// List + nested-object fields: mcp_export_fields, comment-template arrays, duration/worklog
// suggestion lists, the three inherit-id lists, and the one-shot issuetype-inject migration.
void LoadListFields(const nlohmann::json& j, TrackerConfig& cfg) {
    if (j.contains("mcp_export_fields") && j["mcp_export_fields"].is_array()) {
        for (const auto& item : j["mcp_export_fields"]) {
            if (item.is_string()) {
                cfg.McpExportFields.push_back(item.get<std::string>());
            }
        }
    }

    LoadTemplateList(j, "quick_comment_templates", cfg.QuickCommentTemplates, GetDefaultQuickCommentTemplates);

    if (j.contains("toolbar") && j["toolbar"].is_object()) {
        try {
            cfg.Toolbar = j["toolbar"].get<ToolbarConfig>();
        } catch (...) { // catch-all-ok: malformed toolbar block → defaults
            cfg.Toolbar = ToolbarConfig::Default();
        }
    } else {
        cfg.Toolbar = ToolbarConfig::Default();
    }
    if (MigrateLegacyViewsToolbarButton(cfg.Toolbar) > 0) {
        LOG_INFO("ConfigManager: rebound legacy toolbar Views button from view.list to the Views Dashboard");
    }

    if (j.contains("keybindings") && j["keybindings"].is_object()) {
        try {
            cfg.Keybindings = j["keybindings"].get<KeybindingsConfig>();
        } catch (...) { // catch-all-ok: malformed keybindings block → defaults
            cfg.Keybindings = KeybindingsConfig::Defaults();
        }
    } else {
        cfg.Keybindings = KeybindingsConfig::Defaults();
    }

    LoadTemplateList(j, "annotate_comment_templates", cfg.AnnotateCommentTemplates, GetDefaultAnnotateCommentTemplates);

    LoadTemplateList(j, "description_templates", cfg.DescriptionTemplates, GetDefaultDescriptionTemplates);

    if (j.contains("duration_suggestions") && j["duration_suggestions"].is_array()) {
        cfg.DurationSuggestions.clear();
        for (const auto& item : j["duration_suggestions"]) {
            if (item.is_string()) {
                cfg.DurationSuggestions.push_back(item.get<std::string>());
            }
        }
    } else {
        cfg.DurationSuggestions = {"15m", "30m", "1h", "2h", "4h", "8h", "1d", "2d", "1w"};
    }

    if (j.contains("worklog_comment_templates") && j["worklog_comment_templates"].is_array()) {
        cfg.WorkLogCommentTemplates.clear();
        for (const auto& item : j["worklog_comment_templates"]) {
            if (item.is_string()) {
                cfg.WorkLogCommentTemplates.push_back(item.get<std::string>());
            }
        }
    } else {
        cfg.WorkLogCommentTemplates = {
            "Investigated and resolved the issue.", "Tested and verified on local environment.",
            "Refactored code and ran static analysis.", "Discussed with team and updated implementation.",
            "Wrote unit tests and verified all passing."};
    }

    LoadInheritFieldIds(j, "new_issue_inherit_field_ids", cfg.NewIssueInheritFieldIds);
    LoadInheritFieldIds(j, "new_issue_inherit_field_ids_plane", cfg.NewIssueInheritFieldIdsPlane);
    LoadInheritFieldIds(j, "new_issue_inherit_field_ids_github", cfg.NewIssueInheritFieldIdsGitHub);
    LoadInheritFieldIds(j, "new_issue_inherit_field_ids_linear", cfg.NewIssueInheritFieldIdsLinear);

    // One-shot migration: inject "issuetype" into the front of all inherit lists if absent.
    cfg.MigratedInheritIssueTypeV1 = j.value("migrated_inherit_issuetype_v1", false);
    if (!cfg.MigratedInheritIssueTypeV1) {
        const auto injectIfMissing = [](std::vector<std::string>& list) {
            if (std::find(list.begin(), list.end(), std::string("issuetype")) == list.end()) {
                list.insert(list.begin(), "issuetype");
            }
        };
        injectIfMissing(cfg.NewIssueInheritFieldIds);
        injectIfMissing(cfg.NewIssueInheritFieldIdsPlane);
        injectIfMissing(cfg.NewIssueInheritFieldIdsGitHub);
        injectIfMissing(cfg.NewIssueInheritFieldIdsLinear);
        cfg.MigratedInheritIssueTypeV1 = true;
    }

    MigrateBugReportHotkeyToKeybindings(j, cfg);
    MigrateMenuShortcutKeybindingsV1(j, cfg);
    MigrateMenuShortcutKeybindingsV2(j, cfg);
    MigrateQuickCreateKeybindingV1(j, cfg);
    MigrateGestureKeybindingsV1(j, cfg);
    MigrateGridSearchFocusKeybindingV1(j, cfg);
    // Last: the seeding migrations above pull straight from Defaults(), which already
    // carries the alias sets, less any chord another command holds. V1/V2/V3 may then
    // revisit a seeded row, and they append only the aliases no other command holds, so a
    // trimmed seed stays trimmed. V3 also appends missing Defaults() aliases onto
    // default-family rows left incomplete by earlier flags.
    MigrateZoomHotkeyAliasesV1(j, cfg);
    MigrateZoomHotkeyAliasesV2(j, cfg);
    MigrateZoomHotkeyAliasesV3(j, cfg);
    // After the zoom passes, which only touch zoom rows; seeds whole rows copied from Defaults().
    MigrateActionKeysV1(j, cfg);
    MigrateTabKeysV1(j, cfg);
    MigrateGridColumnKeysV1(j, cfg);
    MigrateTableColumnKeysV1(j, cfg);
    MigrateGlobalKeysV1(j, cfg);
    MigrateShortcutsHelpV1(j, cfg);
    // Last, after every seed and widening (see the function for why).
    RepairMigratedChordCollisionsV1(j, cfg);
}

// Route SMATCHET_TRACKER_TOKEN / SMATCHET_TRACKER_BASE_URL to the active backend's
// credential + origin-URL slots. All three non-Jira arms route off trackerTypeLower:
// the in-app-persisted canonical value is PascalCase ("GitHub"/"Plane"/"Linear"), but
// smatchet_config.json can be hand-edited with lowercase values — DefaultTrackerBackendFactory
// already does a case-insensitive match when selecting the live backend (see
// SmatchetPreferencesUi.cpp's "load path doesn't canonicalize" comment), so comparing raw
// casing here silently fell through to the Jira/default slot for a hand-edited config, exactly
// the CPP_CODE_AUDIT.md #2 class (originally reported for GitHub only; Plane has the same gap).
// Extracted from ApplyOverridesAndClamps to keep that function under the branch cap.
static void RouteTrackerEnvCredentials(TrackerConfig& cfg) {
    std::string trackerTypeLower = cfg.TrackerType;
    std::transform(trackerTypeLower.begin(), trackerTypeLower.end(), trackerTypeLower.begin(),
                   [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; });

    // SMATCHET_TRACKER_TOKEN — tracker API credential (Jira ApiToken / Plane ApiKey / GitHub PAT / Linear key).
    // Trimmed as Preferences trims them: `set NAME=value ` in a Windows shell keeps the trailing space.
    if (const char* rawToken = std::getenv("SMATCHET_TRACKER_TOKEN")) {
        const std::string envToken = TrimCopyAsciiWhitespace(rawToken);
        if (!envToken.empty()) {
            if (trackerTypeLower == "plane") {
                cfg.PlaneApiKey = envToken;
            } else if (trackerTypeLower == "github") {
                cfg.GitHubPat = envToken;
            } else if (trackerTypeLower == "linear") {
                cfg.LinearApiKey = envToken;
            } else {
                cfg.ApiToken = envToken;
            }
        }
    }

    // SMATCHET_TRACKER_BASE_URL — tracker origin URL (Jira→Domain / Plane→PlaneUrl / GitHub→GitHubBaseUrl /
    // Linear→LinearBaseUrl).
    if (const char* rawBase = std::getenv("SMATCHET_TRACKER_BASE_URL")) {
        const std::string envBase = TrimCopyAsciiWhitespace(rawBase);
        if (!envBase.empty()) {
            if (trackerTypeLower == "plane") {
                cfg.PlaneUrl = envBase;
            } else if (trackerTypeLower == "github") {
                cfg.GitHubBaseUrl = envBase;
            } else if (trackerTypeLower == "linear") {
                cfg.LinearBaseUrl = envBase;
            } else {
                cfg.Domain = envBase;
            }
        }
    }
}

// Tri-state boolean env override: "true"/"1" enables, "false"/"0" disables, unset or
// empty leaves `target` untouched, anything else warns and keeps the current value.
// Factored out of ApplyOverridesAndClamps so a new boolean knob costs that function
// no decision points — it sits against the 30-branch lint cap.
static void ApplyEnvBoolOverride(const char* envName, bool& target, const char* keepMsg) {
    const char* raw = std::getenv(envName);
    if (!raw) {
        return;
    }
    std::string s(raw);
    if (s == "true" || s == "1") {
        target = true;
    } else if (s == "false" || s == "0") {
        target = false;
    } else if (!s.empty()) {
        LOG_WARN("ConfigManager: ignoring invalid %s=%s (%s)", envName, s.c_str(), keepMsg);
    }
}

// Env-var + CLI overrides applied post-disk-read, plus the final post-override safety clamps.
void ApplyOverridesAndClamps(const ConfigManager::CliOverrides& cli, TrackerConfig& cfg) {
    if (const char* envDbPath = std::getenv("SMATCHET_DB_PATH")) {
        cfg.DbPath = envDbPath;
    }
    if (const char* envBackend = std::getenv("SMATCHET_BACKEND_TYPE")) {
        cfg.TrackerType = envBackend;
    } else if (const char* envTracker = std::getenv("SMATCHET_TRACKER_TYPE")) {
        cfg.TrackerType = envTracker;
    }
    if (const char* envMcpPort = std::getenv("SMATCHET_MCP_PORT")) {
        try {
            cfg.McpPort = std::stoi(envMcpPort);
        } catch (...) { // catch-all-ok: stoi on env var — keep default port
        }
    }
    if (const char* envMcpRemote = std::getenv("SMATCHET_MCP_ALLOW_REMOTE")) {
        std::string s(envMcpRemote);
        cfg.McpAllowRemote = (s == "true" || s == "1");
    }
    // SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK — opt out of the tokenless-loopback
    // 401 while keeping the secure default ON. Used by single-tenant CI runners
    // that --spawn an ephemeral child and drive it over loopback MCP without
    // provisioning a token; on a throwaway runner "any local process" is just the
    // CI job itself, so the defence the default adds (a co-resident process
    // reaching the registry) does not apply. This flag gates UNAUTHENTICATED
    // local MCP access, so it fails CLOSED: only an explicit "false"/"0" disables
    // it; an unset, empty, or malformed value preserves the secure default.
    if (const char* envReqTok = std::getenv("SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK")) {
        std::string s(envReqTok);
        if (s == "true" || s == "1") {
            cfg.McpRequireTokenOnLoopback = true;
        } else if (s == "false" || s == "0") {
            cfg.McpRequireTokenOnLoopback = false;
        } else if (!s.empty()) {
            LOG_WARN(
                "ConfigManager: ignoring invalid SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK=%s (keeping secure default)",
                s.c_str());
        }
    }

    // SMATCHET_UPDATE_CHECK=0 — opt the whole process out of the startup
    // "check GitHub for a newer release" round-trip. The screenshot-diff driver
    // (scripts/dev/test-screenshot-diff.sh) sets it for every bucket-C capture:
    // the check is async and network-timed, so on some runs its completion lands
    // between the child's first frame and the scenario's, painting the "Update
    // Available" modal over the capture (whole-frame diff, plus release-note text
    // that would rot on every release). The scenario-side quiesce suppresses the
    // modal once it exists; this knob kills it at the source, so there is no
    // completion frame to race at all. Only an explicit "false"/"0" disables the
    // check; anything else keeps the default-on behaviour.
    ApplyEnvBoolOverride("SMATCHET_UPDATE_CHECK", cfg.UpdateCheckEnabled, "keeping configured value");

    // Route SMATCHET_TRACKER_TOKEN / SMATCHET_TRACKER_BASE_URL to the active backend's cfg slots.
    RouteTrackerEnvCredentials(cfg);

    // SMATCHET_LOG_LEVEL — minimum log verbosity: trace|debug|info|warn|error.
    if (const char* envLog = std::getenv("SMATCHET_LOG_LEVEL")) {
        if (envLog[0] != '\0') {
            cfg.LogMinLevel = envLog;
        }
    }

    // Option 4 overrides (CLI parameters) — win over env.
    if (cli.HasDbPath) {
        cfg.DbPath = cli.DbPath;
    }
    if (cli.HasBackendType) {
        cfg.TrackerType = cli.BackendType;
    }
    if (cli.HasMcpPort) {
        cfg.McpPort = cli.McpPort;
    }
    if (cli.HasMcpAllowRemote) {
        cfg.McpAllowRemote = cli.McpAllowRemote;
    }

    // Post-override clamp and safety bounds checking.
    if (cfg.ImportMaxConcurrent < 1)
        cfg.ImportMaxConcurrent = 1;
    if (cfg.ImportMaxConcurrent > 32)
        cfg.ImportMaxConcurrent = 32;
    if (cfg.GridEndWheelSwallowsBeforeHorizontal < 0)
        cfg.GridEndWheelSwallowsBeforeHorizontal = 0;
    if (cfg.GridEndWheelSwallowsBeforeHorizontal > 32)
        cfg.GridEndWheelSwallowsBeforeHorizontal = 32;
    if (cfg.McpPort < 1 || cfg.McpPort > 65535) {
        cfg.McpPort = SmatchetDefaults::Mcp::kDefaultPort;
    }
}

} // namespace

// ConfigManager — annotate-analysis persistence.

AnnotateAnalysisConfig ConfigManager::LoadAnnotateAnalysis() {
    AnnotateAnalysisConfig b;
    nlohmann::json j = LoadMergedConfigJson(&b.FromUnreadableFile);
    if (!j.contains("annotate_analysis") || !j["annotate_analysis"].is_object()) {
        return b;
    }
    const nlohmann::json& ba = j["annotate_analysis"];
    b.P4Executable = ba.value("p4_exe", b.P4Executable);
    b.P4VcExecutable = ba.value("p4vc_exe", b.P4VcExecutable);
    b.TimelapseCommandTemplate = ba.value("timelapse_cmd", std::string());
    b.ChangeCommandTemplate = ba.value("change_cmd", std::string());
    b.AiChatUrl = ba.value("ai_chat_url", std::string());
    b.DefaultMaxFrames = ba.value("default_max_frames", b.DefaultMaxFrames);
    b.ChangelistCacheMaxEntries = ba.value("cl_cache_max", b.ChangelistCacheMaxEntries);
    // Clamp on load so a hand-edited out-of-range value can't reach the worker cache sizing
    // (AnnotateAnalysisUi_Worker.cpp). Mirrors the UI InputInt range (16..8192).
    if (b.ChangelistCacheMaxEntries < 16) {
        b.ChangelistCacheMaxEntries = 16;
    } else if (b.ChangelistCacheMaxEntries > 8192) {
        b.ChangelistCacheMaxEntries = 8192;
    }
    b.ShowRawCallstack = ba.value("show_raw_callstack", b.ShowRawCallstack);
    b.CallstackTrackerFieldId = ba.value("callstack_jira_field_id", std::string());
    b.LastFoundClTrackerFieldId = ba.value("last_found_cl_jira_field_id", std::string());
    b.LastOccurrencesTrackerFieldId = ba.value("last_occurrences_jira_field_id", std::string());
    if (ba.contains("default_ignore_keywords") && ba["default_ignore_keywords"].is_array()) {
        for (const auto& item : ba["default_ignore_keywords"]) {
            if (item.is_string()) {
                b.DefaultIgnoreKeywords.push_back(item.get<std::string>());
            }
        }
    }
    if (ba.contains("path_remaps") && ba["path_remaps"].is_array()) {
        for (const auto& rule : ba["path_remaps"]) {
            if (!rule.is_object()) {
                continue;
            }
            PathRemapRule r;
            r.FromPrefix = rule.value("from", std::string());
            r.ToPrefix = rule.value("to", std::string());
            if (!r.FromPrefix.empty()) {
                b.PathRemaps.push_back(std::move(r));
            }
        }
    }
    if (ba.contains("ui_colors") && ba["ui_colors"].is_object()) {
        const nlohmann::json& uc = ba["ui_colors"];
        auto loadRgba = [&uc](const char* key, float* out) {
            if (!uc.contains(key) || !uc[key].is_array() || uc[key].size() < 4) {
                return;
            }
            try {
                float tmp[4];
                for (int i = 0; i < 4; ++i) {
                    tmp[i] = static_cast<float>(uc[key][i].get<double>());
                }
                std::memcpy(out, tmp, sizeof(tmp));
            } catch (...) { // catch-all-ok: malformed RGBA in config — keep default color
            }
        };
        loadRgba("status_info", b.UiColors.StatusInfo);
        loadRgba("status_error", b.UiColors.StatusError);
        loadRgba("status_warning", b.UiColors.StatusWarning);
        loadRgba("find_highlight", b.UiColors.FindHighlight);
        loadRgba("text_disabled", b.UiColors.TextDisabled);
        loadRgba("import_existing", b.UiColors.ImportExisting);
        loadRgba("cl_tooltip_title", b.UiColors.ClTooltipTitle);
    }
    return b;
}

// ConfigManager — Load(CliOverrides).

namespace {

/// The in-process Load cache holds a plain `Load()` image, so it is only usable when no ephemeral
/// env/CLI override has been folded into the config being returned.
bool CliOverridesAllowCache(const ConfigManager::CliOverrides& cli) {
    return !cli.HasDbPath && !cli.HasBackendType && !cli.HasMcpPort && !cli.HasMcpAllowRemote;
}

#if defined(_WIN32) || defined(__ANDROID__)
// The legacy-secret migration re-save (see LoadImpl's ordering note). Not ConfigManager::Save: that
// drains a queued UI snapshot and then writes this older image on top, reverting the snapshot's edits.
// Returns false when the file now holds an image other than `cfg`.
bool RunLegacySecretMigration(const TrackerConfig& cfg, const nlohmann::json& j, const SecretMigrationFlags& migrate) {
#if defined(__ANDROID__)
    (void)migrate;
    LOG_INFO("ConfigManager: migrating legacy plaintext secret(s) to Keystore-protected storage "
             "(audit H2 fail-closed re-save: unseal-able secrets re-sealed, the rest dropped).");
#elif defined(SMATCHET_WITH_WHISPER)
    LOG_INFO("ConfigManager: migrating legacy plaintext secret(s) to DPAPI-protected storage "
             "(mcp=%d ai=%d anthropic=%d deepseek=%d whisper=%d)",
             migrate.McpAuthToken ? 1 : 0, migrate.AiApiKey ? 1 : 0, migrate.AiAnthropicApiKey ? 1 : 0,
             migrate.AiDeepSeekApiKey ? 1 : 0, migrate.WhisperApiKey ? 1 : 0);
#else
    LOG_INFO("ConfigManager: migrating legacy plaintext secret(s) to DPAPI-protected storage "
             "(mcp=%d ai=%d anthropic=%d deepseek=%d)",
             migrate.McpAuthToken ? 1 : 0, migrate.AiApiKey ? 1 : 0, migrate.AiAnthropicApiKey ? 1 : 0,
             migrate.AiDeepSeekApiKey ? 1 : 0);
#endif
    return smatchet::config_detail::SaveSecretMigration(cfg, j);
}
#endif

namespace {

// The merged file with the running values laid over it, both from the same side of a whole-image write that changes
// running values (ConfigManager_Save.cpp, SettleWindow): a read between that file write and the retirement of the
// running values it replaces would pair one side's tracker site with the other side's token. Such a window lasts one
// config file write; a read that finds one open waits for it to close. `skipRunningValues` (a read for a write, or of
// the file alone): nothing is laid over the file, so there is nothing to pair.
nlohmann::json ReadWithRunningValues(bool skipRunningValues, bool& hasSetupConfig, bool& hasRunningValues,
                                     bool& unreadable, bool& damaged) {
    // A window still open after this is a stuck writer: read as things stand rather than stall the caller.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    for (;;) {
        bool settled = true;
        const std::uint64_t before =
            skipRunningValues ? 0 : smatchet::config_detail::WaitForSettledRunningValues(deadline, settled);
        const smatchet::config_detail::ConfigFileRead user =
            smatchet::config_detail::ReadConfigFile(ConfigManager::GetConfigPath());
        unreadable = user.State == smatchet::config_detail::ConfigFileState::Unreadable;
        damaged = user.State == smatchet::config_detail::ConfigFileState::Damaged;
        hasSetupConfig = !user.Json.empty();
        nlohmann::json j = smatchet::config_detail::MergeOverDefaultSettings(user.Json);
        std::uint64_t after = before;
        hasRunningValues = !skipRunningValues && smatchet::config_detail::ApplyRunningValues(j, &after);
        if (skipRunningValues || (settled && after == before)) {
            return j;
        }
        if (!settled || std::chrono::steady_clock::now() >= deadline) {
            LOG_WARN("ConfigManager: a config save did not finish replacing the values a restart applies in time; "
                     "this load may pair settings from before and after it");
            return j;
        }
    }
}

// Every field group of the file, each on its own; see the comment inside.
void LoadFieldGroups(const nlohmann::json& j, TrackerConfig& cfg, SecretMigrationFlags& migrate) {
    // Load each field group under its own try/catch so a single type-mismatched key (for
    // example a string where a number is expected) can drop only that one group, never abort
    // the secret or list groups that follow. A shared try/catch previously let one bad scalar
    // skip secret loading, leaving the secrets empty, which a later save then persisted as
    // empty and permanently wiped the stored tokens.
    const auto loadGroup = [](const char* group, auto&& fn) {
        try {
            fn();
        } catch (const std::exception& ex) {
            LOG_ERROR("ConfigManager: Load() parse error in %s: %s", group, ex.what());
        } catch (...) {
            LOG_ERROR("ConfigManager: Load() parse error in %s (unknown)", group);
        }
    };
    loadGroup("scalar fields", [&] { LoadScalarFields(j, cfg); });
    loadGroup("secret fields", [&] { LoadSecretFields(j, cfg, migrate); });
    // Groups of their own: they must run even when the one above stopped half way.
    loadGroup("undecrypted secrets", [&] { smatchet::config_detail::NoteUndecryptedSecrets(j, cfg); });
    loadGroup("secret sites", [&] { smatchet::config_detail::WithholdSecretsOfOtherSites(j, cfg); });
    loadGroup("enum and clamped fields", [&] { LoadEnumAndClampedFields(j, cfg); });
#if defined(SMATCHET_WITH_WHISPER)
    loadGroup("whisper fields", [&] { LoadWhisperFields(j, cfg); });
#endif
    loadGroup("list fields", [&] { LoadListFields(j, cfg); });
    loadGroup("lua consent fields", [&] { LoadLuaConsentFields(j, cfg); });
    loadGroup("jira backend extras", [&] { LoadJiraBackendExtras(j, cfg, migrate); });
}

} // namespace

// How long a Load off the UI thread keeps the defaults it returned for an unreadable config file. Callers load per
// frame and per tracker request, so without a cached image each of them would touch the disk for as long as the file
// stays unreadable. The UI thread keeps them until the cache is invalidated or a worker's read replaces them: it never
// reads a file that may be on a drive that stopped answering just to try again.
constexpr std::chrono::seconds kUnreadableImageLife{2};

// When the cached image, if it is flagged FromUnreadableFile, stops being served. Guarded by GetCacheMutexRef().
std::chrono::steady_clock::time_point& UnreadableImageExpiryRef() {
    static std::chrono::steady_clock::time_point expiry;
    return expiry;
}

// Makes `cfg` the image later loads get. `readGeneration` is the cache generation when its read began.
void KeepLoadedImage(const TrackerConfig& cfg, std::uint64_t readGeneration) {
    std::lock_guard<std::mutex> lock(GetCacheMutexRef());
    std::uint64_t& generation = smatchet::config_detail::GetConfigCacheGenerationRef();
    // A write since this read began makes this image old: its caller gets it, but it is not kept.
    if (readGeneration != generation) {
        return;
    }
    if (GetHasCachedConfigRef() && GetCachedConfigRef().FromUnreadableFile && !cfg.FromUnreadableFile) {
        // The file answers again: LoadSaved's own image of it may hold defaults as well, so drop that one.
        ++generation;
    }
    GetCachedConfigRef() = cfg;
    GetHasCachedConfigRef() = true;
    UnreadableImageExpiryRef() = std::chrono::steady_clock::now() + kUnreadableImageLife;
}

// What a profile with no user settings starts with, unless the default-settings layer says otherwise.
void ApplyNoSetupDefaults(const nlohmann::json& j, bool hasSetupConfig, bool unreadable, bool damaged,
                          TrackerConfig& cfg) {
    if (hasSetupConfig) {
        return;
    }
    if (!j.contains("read_only_mode")) {
        cfg.ReadOnlyMode = true;
        // Not when the file may have held a read-only mode the user chose: the first connection must not end that.
        cfg.ReadOnlyModeFirstRun = !unreadable && !damaged;
    }
    if (unreadable) {
        // Not a first run: the startup notice explains it (#2646). Nor an old layout: the version is unknown and cannot
        // be saved, so the boot-time layout migration would reset the user's imgui.ini on every start.
        cfg.LayoutSchemaVersion = ConfigManager::kCurrentLayoutSchemaVersion;
        return;
    }
    if (!j.contains("show_preferences_window")) {
        cfg.ShowPreferencesWindow = true;
    }
}

/// The shared Load body. `forWriteLock` is set only by `LoadTrackerConfigForUpdate` (#2191), and
/// turns off the two behaviors that are wrong for a read taken INSIDE the config write lock: the
/// Load cache (stale by construction there) and the legacy-secret migration re-`Save` (a re-entry
/// of the non-recursive RMW mutex, i.e. a deadlock). See ConfigManager_Internal.h for why dropping
/// that re-save loses nothing.
TrackerConfig LoadImpl(const ConfigManager::CliOverrides& cli, bool forWriteLock) {
    bool canUseCache = !forWriteLock && CliOverridesAllowCache(cli);
    std::uint64_t cacheGeneration = 0;
    if (canUseCache) {
        std::lock_guard<std::mutex> lock(GetCacheMutexRef());
        cacheGeneration = smatchet::config_detail::GetConfigCacheGenerationRef();
        // cppcheck-suppress knownConditionTrueFalse ; cache flag is set by Invalidate/Store paths cppcheck does not
        // model
        if (GetHasCachedConfigRef() && (!GetCachedConfigRef().FromUnreadableFile || UiThreadAffinity::IsOnUiThread() ||
                                        std::chrono::steady_clock::now() < UnreadableImageExpiryRef())) {
            return GetCachedConfigRef();
        }
    }

    // A key that waits for a restart keeps its running value here too: a tracker call loads the config per request,
    // and would otherwise reach the new site while the grid still shows the old one.
    bool hasSetupConfig = false;
    bool hasRunningValues = false;
    bool unreadable = false;
    bool damaged = false;
    nlohmann::json j = ReadWithRunningValues(forWriteLock, hasSetupConfig, hasRunningValues, unreadable, damaged);
    TrackerConfig cfg;
    cfg.FromUnreadableFile = unreadable;
    cfg.DbPath = SmatchetDefaults::kDefaultDbPath;
    cfg.TrackerType = SmatchetDefaults::kDefaultBackendType;
    cfg.McpPort = SmatchetDefaults::Mcp::kDefaultPort;
    SecretMigrationFlags migrate;

    if (!j.empty()) {
        LoadFieldGroups(j, cfg, migrate);
    } else {
        MarkKeybindingMigrationsAppliedForFreshProfile(cfg);
    }

    // Hydrate extras into [0]+[1+] before the legacy-secret migration Save. LoadJiraBackendExtras
    // leaves JSON extras in JiraBackends; Save's PrepareForPersist would otherwise treat extras[0]
    // as the first instance and drop that site from jira_backends.
    smatchet::jira_backends::AdoptLoadedExtras(cfg);

    ApplyNoSetupDefaults(j, hasSetupConfig, unreadable, damaged, cfg);

    // AgentsMdGlobalPath default-at-Load (vs default-at-construct): blank in-memory state means
    // "user has not picked a path"; only here do we know the platform shared dir. Resolving at
    // construct time would lose the ability to distinguish blank-by-default from blank-by-user.
    if (cfg.AgentsMdGlobalPath.empty()) {
        const std::string shared = ConfigManager::GetPlatformSharedUserDataDirectory();
        // The path is saved with the settings, and text that is not UTF-8 would fail every save (#3029). Only a POSIX
        // folder name can be that.
        if (!shared.empty() && smatchet::textmatch::IsValidUtf8(shared)) {
            cfg.AgentsMdGlobalPath = shared + "agents.md";
        }
    }

#if defined(_WIN32) || defined(__ANDROID__)
    // Win32: only MCP gets an eager legacy cleanup here; older secrets keep their established lazy
    // migration behavior. Android (audit H21357#1357): migrate.LegacyPlaintext is set for ANY
    // plaintext fallback, so this re-Save eagerly re-seals (or fail-closed drops) every legacy secret.
    // Ordering note, backlog #15: this migration re-save runs BEFORE the env/CLI override block below, by design.
    // - cfg here reflects what disk contained, with the legacy plaintext token already decoded into McpAuthToken.
    //   The re-save re-encrypts McpAuthToken into mcp_auth_token_enc on disk, which is the whole point of the
    //   migration.
    // - The env/CLI overrides DbPath, TrackerType, McpPort and McpAllowRemote are ephemeral and must NOT persist.
    //   They are meant to take effect this process only. Re-saving AFTER overrides would write override values
    //   back to disk and pollute the next launch when the env/CLI is no longer set.
    // - Consequence: for the rest of this Load, in-memory cfg (and the cache filled at the bottom) hold
    //   override-applied values while disk holds pre-override values. RecordOverrides keeps the latter, and a save of
    //   this cfg writes them.
    // With running values in `j` it is not the file's content: the migration waits for the next start.
    if (migrate.Any() && !forWriteLock && !hasRunningValues && !RunLegacySecretMigration(cfg, j, migrate)) {
        // The file now holds a newer image (a queued snapshot, or another writer's): caching this one
        // would hand later Load() callers values the disk no longer has.
        canUseCache = false;
    }
#endif

    // Env-var + CLI overrides (applied post-disk-read), then the final post-override clamps.
    smatchet::config_detail::OverridableSettings saved = smatchet::config_detail::CaptureOverridable(cfg);
    ApplyOverridesAndClamps(cli, cfg);
    smatchet::config_detail::SettleWithheldSecrets(j, cfg, /*log=*/!forWriteLock);
    smatchet::config_detail::RecordOverrides(std::move(saved), cfg);
    // Publish the tunable caps / timeouts so call sites without a config handle (pure helpers,
    // worker threads) read the same values via smatchet::limits::Get().
    smatchet::limits::Set(cfg.Limits);
    if (!cfg.JiraBackends.empty()) {
        cfg.JiraBackends[0].Domain = cfg.Domain;
        cfg.JiraBackends[0].Email = cfg.Email;
        cfg.JiraBackends[0].ApiToken = cfg.ApiToken;
    }
    smatchet::jira_backends::ApplyActiveLiveFields(cfg);

    if (canUseCache) {
        KeepLoadedImage(cfg, cacheGeneration);
    }

    return cfg;
}

} // namespace

TrackerConfig ConfigManager::Load(const CliOverrides& cli) {
    using smatchet::config_detail::HasPublishedReadOnly;
    bool published = HasPublishedReadOnly();
    TrackerConfig cfg = LoadImpl(cli, /*forWriteLock=*/false);
    // A published mode that ended during the read is in the file now, but this image may be older: read again.
    for (int attempt = 0; published && !HasPublishedReadOnly() && attempt < 3; ++attempt) {
        cfg = LoadImpl(cli, /*forWriteLock=*/false);
        published = HasPublishedReadOnly();
    }
    smatchet::config_detail::ApplyPublishedReadOnly(cfg);
    return cfg;
}

void ConfigManager::SetLiveConfigKey(const std::string& jsonKey, const nlohmann::json& value, TrackerConfig& live) {
    nlohmann::json one = nlohmann::json::object();
    one[jsonKey] = value;
    TrackerConfig parsed = live;
    SecretMigrationFlags unused;
    LoadFieldGroups(one, parsed, unused); // the clamps and spellings a load applies
    CopyConfigKey(jsonKey, parsed, live);
    if (jsonKey == "read_only_mode") {
        live.ReadOnlyModeFirstRun = false; // the user's own choice from now on (#2952)
    }
    smatchet::config_detail::NoteKeyChosen(jsonKey, live);
}

namespace smatchet {
namespace config_detail {

TrackerConfig LoadTrackerConfigForUpdate() { return LoadImpl(ConfigManager::CliOverrides(), /*forWriteLock=*/true); }

} // namespace config_detail
} // namespace smatchet
