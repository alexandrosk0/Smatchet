// App-level view + chrome command handlers (see AppViewCommands.h). These replicate,
// behind the unified command registry, the effects the hardcoded keyboard shortcuts
// used to apply inline in SmatchetUI. Every handler mutates `g_ui` (UI-thread owned)
// and so hops to the UI thread via RunOnUiThreadAsCommandResult.

#include "Commands/AppViewCommands.h"

#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/MainThreadDispatch.h"
#include "Config/ConfigManager.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetBottomPanelDrag.h"
#include "Ui/SmatchetViewVisibility.h" // ViewSlot

#include <string>
#include <utility>

#include <nlohmann/json.hpp>

// Same singleton accessed by SmatchetUI.cpp — file-static definition lives there.
extern UiDrawSession g_ui;

namespace smatchet {
namespace cmd {

namespace {

// "show" forces open, "hide" forces closed, anything else (default) toggles.
std::string ReadAction(const nlohmann::json& args) {
    return args.is_object() ? args.value("action", std::string("toggle")) : std::string("toggle");
}

bool ResolveTarget(const std::string& action, bool current) {
    if (action == "show") {
        return true;
    }
    if (action == "hide") {
        return false;
    }
    return !current; // default "toggle"
}

// Side-bar / bottom-panel visibility (was: handlePanelVisibilityShortcuts). All three go through
// SmatchetBottomPanelDrag, which also keeps the persisted cfg flags in step.
CommandResult SetPanel(IMainThreadPoster& app, ViewSlot slot, const std::string& action) {
    return RunOnUiThreadAsCommandResult(app, [slot, action]() {
        bool target;
        if (slot == ViewSlot::BottomPanel) {
            // The bottom panel is hidden/shown by closing/restoring the windows docked
            // in it (an empty node is what collapses), so it routes through the shared
            // collapse/expand helpers — same path as the P4V-style drag gestures and
            // the View menu. Current state is the LIVE node visibility, not the cfg
            // flag: the user can also empty the panel one tab-close at a time.
            const bool visible = SmatchetBottomPanelDrag::IsPanelVisible();
            target = ResolveTarget(action, visible);
            // No-op when the panel already matches: a redundant "show" must not push
            // the Log tab over the current selection or rewrite the panel height, and
            // a redundant "hide" must not touch the remembered tab set.
            if (target != visible) {
                if (target) {
                    SmatchetBottomPanelDrag::Expand(g_ui, 0.0f);
                } else {
                    SmatchetBottomPanelDrag::Collapse(g_ui);
                }
            }
        } else {
            // The side bars route through the same collapse/expand helpers (live dock
            // visibility, not the cfg flag - the flag is mirrored by the helpers). Primary
            // is the whole right side (Views column + primary side bar); Secondary has no
            // fallback, so a "show" with nothing remembered reports open:false.
            const SmatchetBottomPanelDrag::SideBar bar = slot == ViewSlot::PrimarySideBar
                                                             ? SmatchetBottomPanelDrag::SideBar::Primary
                                                             : SmatchetBottomPanelDrag::SideBar::Secondary;
            const bool visible = SmatchetBottomPanelDrag::IsSideBarVisible(bar);
            target = ResolveTarget(action, visible);
            if (target != visible) {
                if (target) {
                    target = SmatchetBottomPanelDrag::ExpandSideBar(g_ui, bar);
                } else {
                    SmatchetBottomPanelDrag::CollapseSideBar(g_ui, bar);
                }
            } else {
                // A redundant show/hide skips the helpers, but the user may have emptied or
                // refilled the side bar tab by tab since the flag was last mirrored - resync
                // it to the live state so the Save below never persists a stale value.
                SetViewVisible(g_ui.cfg, slot, visible);
            }
        }
        ConfigManager::Save(g_ui.cfg);
        nlohmann::json out;
        out["open"] = target;
        return CommandResult::Success(std::move(out));
    });
}

void RegisterPanel(CommandRegistry& reg, IMainThreadPoster& app, const char* name, const char* label, const char* title,
                   const char* alias, ViewSlot slot) {
    // clang-format off
    // SMATCHET_DEVIATION(rule=duplication; reason=RegisterPanel and ViewToggleCommands.cpp's RegisterToggle share the Command boilerplate (Name/Category/Summary/Title/alias) by construction — the two registrars bind different handler shapes (cfg-slot panel vs session-flag window) and merging them would couple the AppView and ViewToggle command families; owner=commands; revisit=when a shared command-builder helper lands)
    // clang-format on
    Command c;
    c.Name = name;
    c.Category = "view";
    c.Summary = std::string("Toggle ") + label + " visibility.";
    // Short display label + a view.toggle.* alias so the Recently Used Views LRU (which
    // only admits view.toggle.* ids) can record and re-dispatch these chrome toggles.
    c.Title = title;
    if (alias != nullptr) {
        c.Aliases.push_back(alias);
    }
    c.Destructive = false;
    c.Idempotent = false; // default action toggles
    c.AsyncSafe = true;
    c.Handler = [&app, slot](const nlohmann::json& args, const CommandContext& /*ctx*/) {
        return SetPanel(app, slot, ReadAction(args));
    };
    reg.Register(std::move(c));
}

// Quick-create issue popup opener (quick-create-issue-unreal-context plan). Optional
// args prefill the popup; the open-frame seed consumes then clears them.
void RegisterQuickCreateOpen(CommandRegistry& reg, IMainThreadPoster& app) {
    Command c;
    c.Name = "issue.quick_create.open";
    c.Category = "issue";
    c.Summary = "Open the quick-create issue popup (engine-context-prefilled description).";
    c.Destructive = false;
    c.Idempotent = true;
    c.AsyncSafe = true;
    c.Handler = [&app](const nlohmann::json& args, const CommandContext& /*ctx*/) {
        std::string summary;
        std::string description;
        std::string project;
        std::string issueType;
        if (args.is_object()) {
            summary = args.value("summary", std::string());
            description = args.value("description", std::string());
            project = args.value("project", std::string());
            issueType = args.value("issuetype", std::string());
        }
        return RunOnUiThreadAsCommandResult(app, [summary, description, project, issueType]() {
            g_ui.showQuickCreateIssue = true;
            g_ui.quickCreateOpenLatch = true;
            g_ui.quickCreateArgSummary = summary;
            g_ui.quickCreateArgDescription = description;
            g_ui.quickCreateArgProject = project;
            g_ui.quickCreateArgIssueType = issueType;
            return CommandResult::Success(nlohmann::json::object());
        });
    };
    reg.Register(std::move(c));
}

// The app-wide action keys' commands (INPUT_UX_AUDIT.md #148, #149, #151). Each one latches a request the
// owning window consumes when it next draws, and refuses up front when there is nothing to do (no unsaved change,
// no Views dashboard on screen), so a CLI, MCP or Lua caller is told. A request whose window does not draw within
// UiDrawSession::kActionRequestFrames (a grid pane hidden behind another tab) expires unused.
// Whether a KEY PRESS may run them is SmatchetUI::dispatchKeybindings' decision (Ui/ActionKeysPure.h).
Command MakeActionKeyCommand(const char* name, const char* category, const char* summary) {
    Command c;
    c.Name = name;
    c.Category = category;
    c.Summary = summary;
    c.Destructive = false;
    c.Idempotent = true;
    c.AsyncSafe = true;
    return c;
}

bool HasUnsavedView(const UiDrawSession& d) { return d.viewsDirty; }

// The desktop window's show flag says nothing about the mobile shell, which draws the same dashboard as its Views
// page.
bool ViewsDashboardOnScreen(const UiDrawSession& d) {
    return d.effectiveUiMode == EffectiveUiMode::Mobile ? d.mobilePage == MobilePage::Views : d.showViewsDashboard;
}

CommandResult RequestFrames(IMainThreadPoster& app, int UiDrawSession::* latch,
                            bool (*precondition)(const UiDrawSession&), const char* refusal) {
    return RunOnUiThreadAsCommandResult(app, [latch, precondition, refusal]() {
        if (!precondition(g_ui)) {
            return CommandResult::Failure(ErrorCode::HandlerError, refusal);
        }
        g_ui.*latch = UiDrawSession::kActionRequestFrames;
        return CommandResult::Success({{"requested", true}});
    });
}

void RegisterActionKeyCommands(CommandRegistry& reg, IMainThreadPoster& app) {
    {
        Command c = MakeActionKeyCommand("issue.new_draft", "issue",
                                         "Start a new-issue draft row in the focused grid pane, as the + New Issue "
                                         "button does (Ctrl+N). Refused in read-only mode.");
        c.Handler = [&app](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
            return RunOnUiThreadAsCommandResult(app, []() {
                if (g_ui.cfg.ReadOnlyMode) {
                    return CommandResult::Failure(ErrorCode::HandlerError,
                                                  "Read-only mode is on: a new issue cannot be drafted.",
                                                  "Turn Read-Only Mode off first.");
                }
                if (g_ui.focusedPaneId.empty()) {
                    return CommandResult::Failure(ErrorCode::HandlerError, "No grid pane is focused.");
                }
                // The grid's own deferred-action path: the host starts the draft after the focused pane's
                // view and tracker are the live ones (the same hand-off the button uses for an unfocused pane).
                g_ui.paneDeferredActionPaneId = g_ui.focusedPaneId;
                g_ui.paneDeferredActionKind = UiDrawSession::PaneDeferredActionKind::NewIssueDraft;
                return CommandResult::Success({{"requested", true}});
            });
        };
        reg.Register(std::move(c));
    }
    {
        Command c = MakeActionKeyCommand("view.save_active", "view",
                                         "Save the active view's unsaved query change (the unsaved-query strip's "
                                         "Save button, Ctrl+S). Refused when there is no unsaved change.");
        c.Handler = [&app](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
            return RequestFrames(app, &UiDrawSession::viewSaveRequestFrames, &HasUnsavedView,
                                 "The active view has no unsaved query change.");
        };
        reg.Register(std::move(c));
    }
    {
        Command c = MakeActionKeyCommand("view.save_as_new", "view",
                                         "Open the Save as new view dialog for the active view's unsaved query "
                                         "change (the strip's Save as new... button, Ctrl+Shift+S). Refused when "
                                         "there is no unsaved change.");
        c.Handler = [&app](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
            return RequestFrames(app, &UiDrawSession::viewSaveAsRequestFrames, &HasUnsavedView,
                                 "The active view has no unsaved query change.");
        };
        reg.Register(std::move(c));
    }
    {
        Command c = MakeActionKeyCommand("view.dashboard.new_view", "view",
                                         "Create a new saved view from the Views dashboard (Alt+N). Refused while "
                                         "the Views dashboard is closed.");
        c.Idempotent = false;
        c.Handler = [&app](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
            return RequestFrames(app, &UiDrawSession::viewsDashboardNewRequestFrames, &ViewsDashboardOnScreen,
                                 "The Views dashboard is not open.");
        };
        reg.Register(std::move(c));
    }
    {
        Command c = MakeActionKeyCommand("view.dashboard.apply", "view",
                                         "Apply the Views dashboard's edits to the active view and sync (the Apply "
                                         "& Sync button, Ctrl+Enter). Refused while the dashboard is closed.");
        c.Handler = [&app](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
            return RequestFrames(app, &UiDrawSession::viewsDashboardApplyRequestFrames, &ViewsDashboardOnScreen,
                                 "The Views dashboard is not open.");
        };
        reg.Register(std::move(c));
    }
}

} // namespace

void RegisterAppViewCommands(CommandRegistry& reg, IMainThreadPoster& app) {
    if (reg.HasExact("view.sidebar.primary")) {
        return;
    }

    RegisterPanel(reg, app, "view.sidebar.primary", "primary side bar", "Primary Side Bar",
                  "view.toggle.primary_side_bar", ViewSlot::PrimarySideBar);
    RegisterPanel(reg, app, "view.sidebar.secondary", "secondary side bar", "Secondary Side Bar",
                  "view.toggle.secondary_side_bar", ViewSlot::SecondarySideBar);
    RegisterPanel(reg, app, "view.panel.bottom", "bottom panel", "Panel", "view.toggle.panel", ViewSlot::BottomPanel);
    RegisterActionKeyCommands(reg, app);

#if defined(SMATCHET_WITH_AI)
    {
        // Always-reveal: re-pressing while open focuses, never closes (assistant contract).
        Command c;
        c.Name = "view.assistant";
        c.Category = "view";
        c.Summary = "Reveal and focus the Smatchet Assistant side panel.";
        c.Title = "Assistant";
        // view.toggle.* alias so the Recently Used Views LRU can record/re-dispatch it.
        c.Aliases.push_back("view.toggle.assistant");
        c.Destructive = false;
        c.Idempotent = true;
        c.AsyncSafe = true;
        c.Handler = [&app](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
            return RunOnUiThreadAsCommandResult(app, []() {
                g_ui.assistantPanelOpen = true;
                g_ui.requestAssistantFocus = true;
                nlohmann::json out;
                out["open"] = true;
                return CommandResult::Success(std::move(out));
            });
        };
        reg.Register(std::move(c));
    }
#endif

#ifndef SMATCHET_EMBEDDED_IN_UNREAL
    {
        Command c;
        c.Name = "app.fullscreen.toggle";
        c.Category = "app";
        c.Summary = "Toggle borderless full-screen (standalone window only).";
        c.Destructive = false;
        c.Idempotent = false;
        c.AsyncSafe = true;
        c.Handler = [&app](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
            return RunOnUiThreadAsCommandResult(app, []() {
                g_ui.requestFullScreenToggle = true;
                return CommandResult::Success(nlohmann::json::object());
            });
        };
        reg.Register(std::move(c));
    }
#endif

    {
        Command c;
        c.Name = "app.dock_debug.toggle";
        c.Category = "app";
        c.Summary = "Toggle the dockspace debug overlay.";
        c.DeveloperOnly = true;
        c.Destructive = false;
        c.Idempotent = false;
        c.AsyncSafe = true;
        c.Handler = [&app](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
            return RunOnUiThreadAsCommandResult(app, []() {
                g_ui.showDockDebug = !g_ui.showDockDebug;
                nlohmann::json out;
                out["open"] = g_ui.showDockDebug;
                return CommandResult::Success(std::move(out));
            });
        };
        reg.Register(std::move(c));
    }

    {
        Command c;
        c.Name = "app.bug_report.open";
        c.Category = "app";
        c.Summary = "Open the Log-a-Bug report window.";
        c.Destructive = false;
        c.Idempotent = true;
        c.AsyncSafe = true;
        c.Handler = [&app](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
            return RunOnUiThreadAsCommandResult(app, []() {
                g_ui.showBugReport = true;
                g_ui.bugReportOpenLatch = true;
                g_ui.bugReportInclScreenshot = g_ui.cfg.BugReportScreenshotDefault;
                return CommandResult::Success(nlohmann::json::object());
            });
        };
        reg.Register(std::move(c));
    }

    RegisterQuickCreateOpen(reg, app);

    {
        Command c;
        c.Name = "app.about.open";
        c.Category = "app";
        c.Summary = "Open the About Smatchet window.";
        c.Destructive = false;
        c.Idempotent = true;
        c.AsyncSafe = true;
        c.Handler = [&app](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
            return RunOnUiThreadAsCommandResult(app, []() {
                g_ui.showAbout = true;
                // The latch, not just the flag: GatherAboutInfo runs on the draw thread
                // and the modal keys its one-shot snapshot + OpenPopup off this.
                g_ui.aboutOpenLatch = true;
                return CommandResult::Success(nlohmann::json::object());
            });
        };
        reg.Register(std::move(c));
    }
}

} // namespace cmd
} // namespace smatchet
