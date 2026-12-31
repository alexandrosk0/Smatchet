// ui.* / grid.* interaction commands — font-size zoom, "open view" palette
// shortcut, the settings-search focus, and grid selection clear. These are the app-global, rebindable
// registry commands behind the menu-bar shortcuts (Zoom In/Out/Reset, Open
// View, Clear Selection); see docs/plans/keybindings-menu-shortcuts-fix.md.
// Like ViewToggleCommands.cpp the handlers mutate `g_ui` (UI-thread-owned), so
// every effect hops to the UI thread via RunOnUiThreadAsCommandResult.
// Strict-lint zone (Commands/): LOG_* only, no raw new/delete, obj["k"]=v.

#include "BuiltinCommands_Internal.h"

#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/MainThreadDispatch.h"

// fan-in Phase 6: every app use in this TU is the IMainThreadPoster upcast for the UI-thread
// hop, so it takes the narrow poster ref and drops AppController.h entirely.
#include <nlohmann/json.hpp> // this TU constructs nlohmann::json directly.
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetPrefsSearchFocus.h"

#include <string>
#include <utility>

namespace smatchet {
namespace cmd {

using builtin_detail::LiveConfig;
using builtin_detail::MakeCommand;
using builtin_detail::WriteLiveConfigKey;

namespace {

// Per-frame zoom: the renderer derives ImGui's FontGlobalScale from
// cfg.FontSizePt (no atlas rebuild), so a zoom command only needs to set the
// field and persist it. `reset` snaps to the shared default; otherwise `delta`
// nudges the current value. Clamped to the legible range via the single
// SmatchetDefaults::kFontSize*Pt source of truth (shared with config load +
// the menu enable-gates).
// Before the first frame `live.Config` still holds the defaults: saving it whole would reset the user's settings file,
// the tracker address and tokens included (#3091). The size then comes from the file and only its key is written.
CommandResult AdjustFontSize(const LiveConfig& live, int delta, bool reset) {
    return RunOnUiThreadAsCommandResult(live.Poster, [live, delta, reset]() {
        const int current = live.Loaded ? live.Config.FontSizePt : ConfigManager::Load().FontSizePt;
        int pt = reset ? SmatchetDefaults::kFontSizeDefaultPt : current + delta;
        if (pt < SmatchetDefaults::kFontSizeMinPt) {
            pt = SmatchetDefaults::kFontSizeMinPt;
        }
        if (pt > SmatchetDefaults::kFontSizeMaxPt) {
            pt = SmatchetDefaults::kFontSizeMaxPt;
        }
        if (live.Loaded) {
            live.Config.FontSizePt = pt;
            // Off the UI thread and coalesced: a zoom gesture can step several times a second, and a
            // synchronous save (config re-read, secret encryption, file write) per step hitches frames.
            smatchet::config_save::EnqueueTrackerConfig(live.Config);
        } else if (!WriteLiveConfigKey(live, "font_size_pt", pt)) {
            return CommandResult::Failure(ErrorCode::HandlerError, "The font size could not be saved.");
        }
        nlohmann::json out;
        out["fontSizePt"] = pt;
        return CommandResult::Success(std::move(out));
    });
}

// The commands that open Preferences and hand it the caret.
void RegisterPreferencesCommands(CommandRegistry& reg, IMainThreadPoster& poster) {
    {
        Command c = MakeCommand("preferences.search.focus",
                                "Open Preferences (raising it if open) and put the caret in its settings search box.",
                                [&poster](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
                                    return RunOnUiThreadAsCommandResult(poster, []() {
                                        g_ui.showPreferences = true;
                                        g_ui.requestPreferencesFocus = true;
                                        smatchet::ui::RequestPrefsSearchFocus();
                                        nlohmann::json out;
                                        out["requested"] = true;
                                        return CommandResult::Success(std::move(out));
                                    });
                                });
        c.Destructive = false;
        c.Idempotent = true; // a second request before the next frame lands on the same box
        c.AsyncSafe = true;
        reg.Register(std::move(c));
    }
    {
        Command c = MakeCommand("app.shortcuts.open",
                                "Open Preferences on the keyboard shortcuts page with the caret in its filter.",
                                [&poster](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
                                    return RunOnUiThreadAsCommandResult(poster, []() {
                                        smatchet::ui::OpenShortcutEditor(g_ui);
                                        nlohmann::json out;
                                        out["requested"] = true;
                                        return CommandResult::Success(std::move(out));
                                    });
                                });
        c.Destructive = false;
        c.Idempotent = true; // a second request before the next frame lands on the same box
        c.AsyncSafe = true;
        reg.Register(std::move(c));
    }
}

} // namespace

void RegisterUiInteractionCommands(CommandRegistry& reg, const LiveConfig& live) {
    IMainThreadPoster& poster = live.Poster;
    if (reg.HasExact("ui.zoom.in")) {
        return;
    }

    {
        Command c = MakeCommand("ui.zoom.in", "Increase the UI font size by one point (max 32).",
                                [live](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
                                    return AdjustFontSize(live, +1, /*reset=*/false);
                                });
        c.Destructive = false;
        c.Idempotent = false; // clamps at 32, but each call nudges until then
        c.AsyncSafe = true;
        reg.Register(std::move(c));
    }
    {
        Command c = MakeCommand("ui.zoom.out", "Decrease the UI font size by one point (min 8).",
                                [live](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
                                    return AdjustFontSize(live, -1, /*reset=*/false);
                                });
        c.Destructive = false;
        c.Idempotent = false;
        c.AsyncSafe = true;
        reg.Register(std::move(c));
    }
    {
        Command c = MakeCommand("ui.zoom.reset", "Reset the UI font size to the default (16).",
                                [live](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
                                    return AdjustFontSize(live, 0, /*reset=*/true);
                                });
        c.Destructive = false;
        c.Idempotent = true; // always lands on the default
        c.AsyncSafe = true;
        reg.Register(std::move(c));
    }
    {
        Command c =
            MakeCommand("ui.open_view", "Open the command palette pre-filtered to the view.toggle.* panel commands.",
                        [&poster](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
                            return RunOnUiThreadAsCommandResult(poster, []() {
                                g_ui.requestCommandPaletteOpen = true;
                                g_ui.requestCommandPaletteFilter = "view.toggle.";
                                return CommandResult::Success({{"opened", true}});
                            });
                        });
        c.Destructive = false;
        c.Idempotent = false; // raises a one-frame open latch
        c.AsyncSafe = true;
        reg.Register(std::move(c));
    }
    RegisterPreferencesCommands(reg, poster);
    {
        Command c = MakeCommand("grid.clear_selection", "Clear the focused grid pane's rectangular selection.",
                                [&poster](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
                                    return RunOnUiThreadAsCommandResult(poster, []() {
                                        g_ui.focusedPane().gridState.RectSel.ClearAll();
                                        return CommandResult::Success({{"cleared", true}});
                                    });
                                });
        c.Destructive = false;
        c.Idempotent = true; // clearing an empty selection is a no-op
        c.AsyncSafe = true;
        reg.Register(std::move(c));
    }
    {
        Command c = MakeCommand("grid.search.focus",
                                "Put the caret in the focused grid pane's search box (the issue search, not the "
                                "command search).",
                                [&poster](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
                                    return RunOnUiThreadAsCommandResult(poster, []() {
                                        // Drawn on the next header pass; expires after a few frames.
                                        g_ui.focusedPane().gridSearchFocusFramesLeft = 3;
                                        return CommandResult::Success({{"requested", true}});
                                    });
                                });
        c.Destructive = false;
        c.Idempotent = true; // a second request before the next frame lands on the same box
        c.AsyncSafe = true;
        reg.Register(std::move(c));
    }
    {
        Command c = MakeCommand("grid.search.add_filter",
                                "Open the focused grid pane's + Filter menu, which adds a condition (status, "
                                "assignee, label, ...) to the pane's view query.",
                                [&poster](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
                                    return RunOnUiThreadAsCommandResult(poster, []() {
                                        // Opened by the pane's chip row on its next draw; expires after a few frames
                                        // when the pane cannot take a condition (a Plane pane, no view loaded).
                                        g_ui.focusedPane().gridFacetMenuFramesLeft = 3;
                                        return CommandResult::Success({{"requested", true}});
                                    });
                                });
        c.Destructive = false;
        c.Idempotent = true; // a second request before the next frame opens the same menu
        c.AsyncSafe = true;
        reg.Register(std::move(c));
    }
}

} // namespace cmd
} // namespace smatchet
