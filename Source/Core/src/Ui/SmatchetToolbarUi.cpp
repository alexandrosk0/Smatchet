// Customizable icon toolbar — render, click dispatch, right-click menus, and the
// Customize Toolbar editor. See docs/plans/shipped/customizable-icon-toolbar.md.

#include "Ui/SmatchetToolbarUi.h"

#include <algorithm>
#include <cfloat>
#include <exception>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "AppController.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Config/ConfigManager.h"
#include "Config/KeybindingsConfig.h" // BoundHotkeyDisplay — surface bound combo on button tooltips
#include "ConfigSaveWorker.h"
#include "FilterDropdown.h"
#include "ITrackerConnectivity.h"
#include "IconsFontAwesome6.h"
#include "Logger.h"
#include "PendingActionTypes.h" // PendingActionTarget
#include "SmatchetLocalization.h"
#include "SmatchetToolbarUi_detail.h"
#include "Ui/SmatchetDialogScope.h"
#include "Ui/SmatchetImGuiFonts.h"
#include "Ui/SmatchetInput.h"
#include "Ui/SmatchetSubmitKeys.h"
#include "Ui/SubmitKeysPure.h"
#include "Ui/SmatchetTheme.h"
#include "Ui/SmatchetToast.h"
#include "Ui/GestureKeys.h"
#include "Ui/SmatchetUiSession.h"
#include "Ui/TouchInputRouter.h"
#include "imgui.h"
#include "imgui_internal.h" // BeginViewportSideBar (pins the bar below the menu)

namespace {

// DR23 — every editor field (LuaCode / ArgsJson / CommandId / Tooltip / icon name) is a
// std::string-backed InputText (SmatchetInput::InputTextStdString), never a fixed char buffer that
// silently truncates. The resize helper this TU used to own now lives in Ui/SmatchetInput.
using SmatchetInput::InputTextMultilineStdString;
using SmatchetInput::InputTextStdString;

const int kArgsOk = static_cast<int>(smatchet::toolbar_editor::ArgsJsonStatus::Ok);

// How long the "not run" notice of a button or shortcut stays up.
const int kNotRunNoticeMs = 6000;
// The "running" and "finished" toasts of a command run from the confirm dialog.
const int kCommandRunNoticeMs = 2500;

// What is wrong with a button's args, in the user's words. The parser's own message is English-only.
const char* ArgsStatusMessage(int status) {
    using smatchet::toolbar_editor::ArgsJsonStatus;
    if (status == static_cast<int>(ArgsJsonStatus::NotObject)) {
        return SmatchetLocalization::T("toolbar.editor.args_not_object",
                                       "Args must be a JSON object, for example {\"key\": 1}.");
    }
    if (status == static_cast<int>(ArgsJsonStatus::TooLarge) || status == static_cast<int>(ArgsJsonStatus::TooDeep)) {
        return SmatchetLocalization::T("toolbar.editor.args_too_big", "Args are too large or too deeply nested.");
    }
    return SmatchetLocalization::T(
        "toolbar.editor.args_invalid",
        "Not valid JSON. Use double quotes and no trailing comma, for example {\"key\": 1}.");
}

bool IsUiPseudoCommand(const std::string& id) {
    return id == "ui.command_palette" || id == "ui.settings" || id == "ui.toolbar_customize";
}

std::string GlyphFor(const ToolbarButton& b) {
    return b.IconGlyph.empty() ? SmatchetToolbarIconGlyph(b.IconName) : b.IconGlyph;
}

bool ButtonEnabled(AppController& app, const ToolbarButton& b) {
    if (b.Kind == ToolbarButtonKind::Lua) {
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
        return true;
#else
        return false;
#endif
    }
    if (b.Kind == ToolbarButtonKind::Command) {
        if (b.CommandId.empty()) {
            return false;
        }
        return IsUiPseudoCommand(b.CommandId) || app.Commands().HasExact(b.CommandId);
    }
    return true; // separators are inert
}

} // namespace

void SmatchetToolbarUi::OpenEditor() { requestEditorOpen_ = true; }

void SmatchetToolbarUi::Draw(AppController& app, TrackerConfig& cfg) {
    if (cfg.Toolbar.Visible) {
        RenderBar(app, cfg);
    }
}

void SmatchetToolbarUi::DrawEditor(AppController& app, TrackerConfig& cfg) { RenderEditor(app, cfg); }

void SmatchetToolbarUi::DispatchButton(AppController& app, const ToolbarButton& b) {
    if (b.Kind == ToolbarButtonKind::Separator) {
        return;
    }
    if (b.Kind == ToolbarButtonKind::Lua) {
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
        std::string err;
        std::string summary;
        if (!app.ExecuteLuaConsoleSnippet(b.LuaCode, err, summary)) {
            LOG_WARN("Toolbar Lua button failed: %s", err.c_str());
        }
#else
        LOG_WARN("Toolbar Lua button ignored: Lua automation not built in this configuration");
#endif
        return;
    }

    if (RunUiAction(b.CommandId)) {
        return;
    }
    smatchet::ui::DispatchCommandWithArgsText(app, b.CommandId, b.ArgsJson,
                                              smatchet::ui::ArgsTextOrigin::ToolbarButton);
}

bool SmatchetToolbarUi::RunUiAction(const std::string& commandId) {
    if (commandId == "ui.toolbar_customize") {
        requestEditorOpen_ = true;
        return true;
    }
    if (commandId == "ui.command_palette") {
        g_ui.requestCommandPaletteOpen = true;
        return true;
    }
    if (commandId == "ui.settings") {
        // Drive the live session flag, not cfg.ShowPreferencesWindow: PersistWindowOpenPreferences
        // copies g_ui.showPreferences over the cfg field at end of frame, so a cfg-only write was
        // reverted before the window ever drew (button appeared to do nothing).
        g_ui.showPreferences = true;
        g_ui.requestPreferencesFocus = true;
        return true;
    }
    return false;
}

namespace {

// A destructive command a button or shortcut asked for, waiting for the user's answer.
struct PendingCommandConfirm {
    std::string CommandId; // empty: nothing waits
    std::string ArgsJson;
    std::string Label;
    smatchet::ui::ArgsTextOrigin Origin = smatchet::ui::ArgsTextOrigin::ToolbarButton;
    bool Open = false; // the question is on ImGui's popup stack
};
PendingCommandConfirm s_commandConfirm; // UI thread only
smatchet::ui::DialogScopeState s_commandConfirmDialog;

std::string CommandLabel(AppController& app, const std::string& commandId) {
    const smatchet::cmd::Command* c = app.Commands().FindLocked(commandId); // copied out at once, never kept
    return c != nullptr && !c->Title.empty() ? c->Title : commandId;
}

const char* NotRunTitle(smatchet::ui::ArgsTextOrigin origin) {
    return origin == smatchet::ui::ArgsTextOrigin::ToolbarButton
               ? SmatchetLocalization::T("toolbar.bad_args.title", "Toolbar button not run")
               : SmatchetLocalization::T("keybindings.bad_args.title", "Shortcut not run");
}

// One notice is enough while it is on screen: a shortcut on the mouse wheel would otherwise raise one per notch.
// Asking the toast manager, not a timer, means a notice the user closed, or one pushed out by others, is raised again
// on the next press. False when it is still up.
bool PushNotRunNotice(const std::string& title, const std::string& body) {
    SmatchetToastManager& toasts = SmatchetToastManager::Instance();
    if (toasts.HasLive(title, body)) {
        return false;
    }
    toasts.Push(title, body, ToastType::Warning, kNotRunNoticeMs);
    return true;
}

void ReportCommandFailure(AppController& app, const std::string& commandId, const smatchet::cmd::CommandError& error,
                          smatchet::ui::ArgsTextOrigin origin) {
    // Ctrl+7 with three tabs open does nothing, as in a browser.
    if (origin == smatchet::ui::ArgsTextOrigin::Shortcut && commandId == "pane.focus" &&
        error.Code == smatchet::cmd::ErrorCode::NotFound) {
        return;
    }
    std::string body = CommandLabel(app, commandId);
    body += ": ";
    body += error.Message.empty() ? SmatchetLocalization::T("cmdpalette.run_failed_unknown",
                                                            "The command failed without an error message.")
                                  : error.Message.c_str();
    // error.Hint is left out: it is written for the command line ("Pass --id=<value>.").
    PushNotRunNotice(NotRunTitle(origin), body);
}

int ResultCount(const nlohmann::json& data, const char* key) {
    const auto it = data.find(key);
    return it != data.end() && it->is_number_integer() ? it->get<int>() : 0;
}

bool ResultFlag(const nlohmann::json& data, const char* key) {
    const auto it = data.find(key);
    return it != data.end() && it->is_boolean() && it->get<bool>();
}

struct WriteCounts {
    int Failed = 0;
    int Queued = 0;
    int Skipped = 0;
};

// The rows or fields a command that returned Ok did not write: its totals, or without totals one entry per field under
// "results".
WriteCounts CountUnwritten(const nlohmann::json& data) {
    WriteCounts counts;
    counts.Failed = ResultCount(data, "failed");
    counts.Queued = ResultCount(data, "queued");
    counts.Skipped = ResultCount(data, "skipped");
    const auto results = data.find("results");
    if (data.find("failed") == data.end() && results != data.end() && results->is_object()) {
        for (const nlohmann::json& entry : *results) {
            if (!entry.is_object()) {
                continue;
            }
            if (!ResultFlag(entry, "ok")) {
                ++counts.Failed;
            } else if (ResultFlag(entry, "queued")) {
                ++counts.Queued;
            }
        }
    }
    return counts;
}

// Says how a command that returned Ok ended: a ticket write may only be queued, wait for a check, or have failed in
// part.
void PushCommandFinishedNotice(const std::string& label, const nlohmann::json& data) {
    std::string title = SmatchetLocalization::T("toolbar.confirm_command.done", "Command finished");
    std::string body = label;
    ToastType type = ToastType::Success;
    if (data.is_object()) {
        const WriteCounts counts = CountUnwritten(data);
        if (ResultFlag(data, "needsReview")) {
            title = SmatchetLocalization::T("toolbar.confirm_command.review", "Check whether it was done");
            body += ": ";
            body += SmatchetLocalization::T("toolbar.confirm_command.review_body",
                                            "The tracker did not answer. Check the issue, then send or discard it in "
                                            "the Offline Queue panel.");
            type = ToastType::Warning;
        } else if (ResultFlag(data, "queued")) {
            title = SmatchetLocalization::T("toolbar.confirm_command.queued", "Queued");
            type = ToastType::Info;
            const auto held = data.find("message"); // why it is not sent on the next reconnect
            if (held != data.end() && held->is_string()) {
                body += ": ";
                body += held->get_ref<const std::string&>();
                type = ToastType::Warning;
            }
        } else if (counts.Failed > 0 || counts.Queued > 0 || counts.Skipped > 0) {
            body += ": ";
            body += SmatchetLocalization::Format("toolbar.confirm_command.counts", "%d failed, %d queued, %d skipped",
                                                 counts.Failed, counts.Queued, counts.Skipped);
            type = counts.Failed > 0 ? ToastType::Error : ToastType::Warning;
        }
    }
    SmatchetToastManager::Instance().Push(title, body, type,
                                          type == ToastType::Success ? kCommandRunNoticeMs : kNotRunNoticeMs);
}

// Runs the command the user said Run to, on a worker like the MCP server's: such a command may send a request to the
// tracker, and its handler goes to the UI thread by itself for what needs it. Its end is reported by a toast.
void RunConfirmedCommand(AppController& app, const PendingCommandConfirm& confirmed) {
    nlohmann::json args;
    if (smatchet::toolbar_editor::ParseToolbarArgsJson(confirmed.ArgsJson, args) !=
        smatchet::toolbar_editor::ArgsJsonStatus::Ok) {
        return; // checked before the question was asked
    }
    SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toolbar.confirm_command.running", "Running command"),
                                          confirmed.Label, ToastType::Info, kCommandRunNoticeMs);
    // Latched here, at the click: the user may focus another pane before the worker starts.
    const auto target = std::make_shared<const PendingActionTarget>(app.LatchPendingActionTarget());
    app.LaunchBackgroundTask([&app, confirmed, args, target]() {
        smatchet::cmd::CommandContext ctx;
        ctx.ScenarioHost = &app;
        ctx.Threading = &app;
        ctx.Source = smatchet::cmd::CommandSource::Internal;
        ctx.ConfirmedDestructive = true;
        ctx.ConfirmedTarget = target;
        const smatchet::cmd::CommandResult r = app.Commands().Dispatch(confirmed.CommandId, args, ctx);
        if (!r.Ok) {
            LOG_WARN("Command \"%s\" failed after the user confirmed it: %s", confirmed.CommandId.c_str(),
                     r.Error.Message.c_str());
        }
        const bool ok = r.Ok;
        const smatchet::cmd::CommandError error = r.Error;
        const nlohmann::json data = r.Data ? *r.Data : nlohmann::json();
        app.PostCompletionToMainThread([&app, confirmed, ok, error, data]() {
            if (!ok) {
                ReportCommandFailure(app, confirmed.CommandId, error, confirmed.Origin);
                return;
            }
            PushCommandFinishedNotice(confirmed.Label, data);
        });
    });
}

// The args the command will get, so two buttons for the same command can be told apart. Long ones scroll.
void DrawConfirmArgs(const std::string& argsJson) {
    if (argsJson.empty() || argsJson == "{}") {
        return;
    }
    const ImVec2 pad = ImGui::GetStyle().WindowPadding;
    const float width = ImGui::GetFontSize() * 28.0f;
    const float textHeight =
        ImGui::CalcTextSize(argsJson.c_str(), nullptr, false, width - 2.0f * pad.x - ImGui::GetStyle().ScrollbarSize).y;
    const float height = std::min(textHeight, ImGui::GetTextLineHeight() * 8.0f) + 2.0f * pad.y;
    if (ImGui::BeginChild("##CommandArgs", ImVec2(width, height), ImGuiChildFlags_Borders)) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(argsJson.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::EndChild();
}

} // namespace

void smatchet::ui::DrawCommandConfirmDialog(AppController& app) {
    PendingCommandConfirm& pending = s_commandConfirm;
    if (pending.CommandId.empty()) {
        return;
    }
    static const char* const kPopup = "Run this command?###CommandConfirm";
    if (!pending.Open) {
        if (AnyModalDialogOpen()) {
            return; // opening over another dialog would close it; the question waits
        }
        ImGui::OpenPopup(kPopup);
        pending.Open = true;
    } else if (!ImGui::IsPopupOpen(kPopup)) {
        pending = PendingCommandConfirm(); // closed from outside: the same as Cancel
        return;
    }
    if (!BeginDialog(s_commandConfirmDialog, kPopup, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
    ImGui::TextUnformatted(pending.Label.c_str());
    if (pending.Label != pending.CommandId) {
        ImGui::TextDisabled("%s", pending.CommandId.c_str());
    }
    DrawConfirmArgs(pending.ArgsJson);
    ImGui::Spacing();
    ImGui::TextUnformatted(SmatchetLocalization::T(
        "toolbar.confirm_command.body", "This command can change or delete something and may not be undoable."));
    ImGui::PopTextWrapPos();
    ImGui::Separator();
    const smatchet::dialogkeys::ConfirmPick pick = ConfirmFooter(
        s_commandConfirmDialog, DestructiveFooter(SmatchetLocalization::T("toolbar.confirm_command.run", "Run")));
    PendingCommandConfirm confirmed;
    if (pick == smatchet::dialogkeys::ConfirmPick::Primary) {
        confirmed = pending;
        ImGui::CloseCurrentPopup();
    }
    if (pick != smatchet::dialogkeys::ConfirmPick::None) {
        pending = PendingCommandConfirm();
    }
    EndDialog(s_commandConfirmDialog);
    if (!confirmed.CommandId.empty()) {
        RunConfirmedCommand(app, confirmed);
    }
}

void smatchet::ui::DispatchCommandWithArgsText(AppController& app, const std::string& commandId,
                                               const std::string& argsJson, ArgsTextOrigin origin) {
    const bool fromToolbar = origin == ArgsTextOrigin::ToolbarButton;
    const char* who = fromToolbar ? "Toolbar" : "Keybindings";
    nlohmann::json args;
    const smatchet::toolbar_editor::ArgsJsonStatus argsStatus =
        smatchet::toolbar_editor::ParseToolbarArgsJson(argsJson, args);
    if (argsStatus != smatchet::toolbar_editor::ArgsJsonStatus::Ok) {
        // Each localized string is copied before the next lookup, which may reuse the buffer.
        const std::string title = NotRunTitle(origin);
        const std::string body =
            fromToolbar
                ? SmatchetLocalization::T("toolbar.bad_args.body",
                                          "Its args are not a valid JSON object. Fix them in Customize Toolbar.")
                : SmatchetLocalization::Format("keybindings.bad_args.body_fix",
                                               "The args for \"%s\" are not a valid JSON object. Clear the shortcut "
                                               "in Preferences, under Shortcuts.",
                                               commandId.c_str());
        if (!PushNotRunNotice(title, body)) {
            LOG_DEBUG("%s: args for command \"%s\" are still not a valid JSON object; not run", who, commandId.c_str());
            return;
        }
        LOG_WARN("%s: args for command \"%s\" are not a valid JSON object (status %d); not run", who, commandId.c_str(),
                 static_cast<int>(argsStatus));
        return;
    }
    smatchet::cmd::CommandContext ctx;
    ctx.ScenarioHost = &app;
    ctx.Threading = &app;
    ctx.Source = smatchet::cmd::CommandSource::Internal;
    const smatchet::cmd::CommandResult r = app.Commands().Dispatch(commandId, args, ctx);
    if (!r.Ok && r.Error.Code == smatchet::cmd::ErrorCode::ConfirmRequired) {
        // The registry refused a destructive command: ask, and run it only on the user's Run.
        if (s_commandConfirm.CommandId.empty()) {
            s_commandConfirm.CommandId = commandId;
            s_commandConfirm.ArgsJson = argsJson;
            s_commandConfirm.Label = CommandLabel(app, commandId);
            s_commandConfirm.Origin = origin;
        }
        return;
    }
    if (!r.Ok) {
        ReportCommandFailure(app, commandId, r.Error, origin);
        LOG_WARN("%s: command \"%s\" failed: %s", who, commandId.c_str(), r.Error.Message.c_str());
    }
}

void SmatchetToolbarUi::RefreshTrackerAppendCache(AppController& app) {
    std::string key;
    const ITrackerBackend* be = app.GetTrackerBackend();
    if (be) {
        key = ConfigManager::NormalizeViewsBackendKey(be->Connectivity().GetTrackerType());
    }
    if (trackerAppendCacheLoaded_ && key == trackerAppendCacheKey_) {
        return; // active backend unchanged — the cached append is still current
    }
    if (trackerAppendLoadInFlight_ && key == trackerAppendLoadInFlightKey_) {
        return; // a load for this exact key is already running; wait for it to land
    }
    // #611 site #7: this runs every RenderBar frame; the persistent-views disk read used to happen
    // here, ON the UI thread, on the first frame after a backend switch (Pillar-2 sub-100ms-but-
    // real block). Move it to a worker: mark in-flight, load off-thread, apply on the UI thread.
    trackerAppendLoadInFlightKey_ = key;
    if (key.empty()) {
        // No active backend → empty append; no disk read needed, settle synchronously.
        trackerAppendCache_.clear();
        trackerAppendCacheKey_ = key;
        trackerAppendCacheLoaded_ = true;
        trackerAppendLoadInFlight_ = false;
        return;
    }
    trackerAppendLoadInFlight_ = true;
    // Lifetime: SmatchetToolbarUi + AppController are app-lifetime; ~AppController joins all
    // LaunchBackgroundTask workers before member teardown, and PostToMainThread no-ops after
    // BeginShutdown() — so capturing `this`/`&app` is safe (same contract as the editor-Save path).
    app.LaunchBackgroundTask([this, &app, key]() {
        const PersistentViewsFile disk = ConfigManager::LoadPersistentViewsFromDisk();
        std::vector<ToolbarButton> append;
        const auto it = disk.Backends.find(key);
        if (it != disk.Backends.end()) {
            append = it->second.ToolbarAppend;
        }
        app.PostCompletionToMainThread([this, key, append]() {
            // Apply only if this load is still the current one — a newer backend switch (or a forced
            // reload that re-kicked under a different key) supersedes an older in-flight result.
            if (trackerAppendLoadInFlightKey_ != key) {
                return; // superseded — discard this stale snapshot
            }
            trackerAppendCache_ = append;
            trackerAppendCacheKey_ = key;
            trackerAppendCacheLoaded_ = true;
            trackerAppendLoadInFlight_ = false;
        });
    });
}

namespace {

// The tooltip a new Command button starts with; picking its command replaces it.
const char* NewButtonTooltip() { return SmatchetLocalization::T("toolbar.editor.new_button", "New button"); }

// Puts the caret in the next field once, after Add command / Add Lua, not while the Enter that pressed the
// button is still down (it would repeat into the field).
bool TakeNewButtonCaret(bool& pending) {
    if (!pending || ImGui::IsKeyDown(ImGuiKey_Enter) || ImGui::IsKeyDown(ImGuiKey_KeypadEnter)) {
        return false;
    }
    pending = false;
    return true;
}

// Single source of the Customize Toolbar popup title: OpenPopup and BeginPopupModal must build
// the byte-identical (translated) string or the popup ID never matches and the editor won't open.
const char* ToolbarEditorPopupTitle() {
    return SmatchetLocalization::WindowTitle("toolbar.editor.title", "Customize Toolbar", "SmatchetToolbarEditor");
}

// Visible label for a toolbar button: the FA glyph when the icon font is loaded,
// otherwise the first whole WORD of the tooltip (or command id) - a 2-byte prefix
// produced unreadable "Ne"/"vi" stubs and could bisect a UTF-8 code point (P2-L4).
std::string ToolbarButtonVisibleLabel(bool iconFontLoaded, const std::string& glyph, const ToolbarButton& b) {
    if (iconFontLoaded && !glyph.empty()) {
        return glyph;
    }
    const std::string& src = !b.Tooltip.empty() ? b.Tooltip : b.CommandId;
    const std::size_t wordEnd = src.find_first_of(" .");
    std::string label = wordEnd == std::string::npos ? src : src.substr(0, wordEnd);
    if (label.empty()) {
        label = "?";
    }
    return label;
}

} // namespace

void SmatchetToolbarUi::RenderBar(AppController& app, TrackerConfig& cfg) {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    const float barH = ImGui::GetFrameHeight() + ImGui::GetStyle().FramePadding.y * 2.0f;
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

    if (ImGui::BeginViewportSideBar("##SmatchetToolbar", vp, ImGuiDir_Up, barH, flags)) {
        // The per-tracker append is loaded once per backend change (not per frame) to keep the
        // render path off the disk; right-click button menus still map only to the global list.
        RefreshTrackerAppendCache(app);
        const std::vector<ToolbarButton> eff = ResolveEffectiveToolbar(cfg.Toolbar, trackerAppendCache_);
        const bool fa = SmatchetAreFaIconsLoaded();

        // The effective bar only drops/merges separators — it never reorders real buttons —
        // so the k-th non-separator on screen is the k-th non-separator in cfg.Toolbar.Buttons.
        // realButtonSrc maps that ordinal back to the global index a right-click menu mutates.
        std::vector<int> realButtonSrc;
        realButtonSrc.reserve(cfg.Toolbar.Buttons.size());
        for (int s = 0; s < static_cast<int>(cfg.Toolbar.Buttons.size()); ++s) {
            if (cfg.Toolbar.Buttons[s].Kind != ToolbarButtonKind::Separator) {
                realButtonSrc.push_back(s);
            }
        }
        int realSeen = 0;

        for (std::size_t i = 0; i < eff.size(); ++i) {
            const ToolbarButton& b = eff[i];
            if (i != 0) {
                ImGui::SameLine();
            }
            if (b.Kind == ToolbarButtonKind::Separator) {
                ImGui::TextDisabled("|");
                continue;
            }

            const int src = (realSeen < static_cast<int>(realButtonSrc.size())) ? realButtonSrc[realSeen] : -1;
            ++realSeen;

            std::string label = ToolbarButtonVisibleLabel(fa, GlyphFor(b), b);
            label += "##tb";
            label += std::to_string(i);

            const bool enabled = ButtonEnabled(app, b);
            if (!enabled) {
                ImGui::BeginDisabled();
            }
            if (ImGui::Button(label.c_str())) {
                DispatchButton(app, b);
            }
            if (!enabled) {
                ImGui::EndDisabled();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                std::string tip = b.Tooltip.empty() ? b.CommandId : b.Tooltip;
                if (b.Kind == ToolbarButtonKind::Command && !b.CommandId.empty()) {
                    // A hover tooltip has room for the whole alias set, unlike the menu
                    // and palette shortcut columns — so surface every combo here, resolved
                    // against the button's OWN args (what DispatchButton dispatches), never
                    // a hardcoded "{}": the args match is semantic and has no fallback.
                    const std::string combo =
                        smatchet::toolbar_editor::ToolbarButtonShortcutDisplay(cfg.Keybindings.Bindings, b);
                    if (!combo.empty()) {
                        tip += "  (";
                        tip += combo;
                        tip += ")";
                    }
                }
                if (b.Kind == ToolbarButtonKind::Command && !enabled) {
                    tip += "  (";
                    tip += SmatchetLocalization::T("toolbar.command_not_found", "command not found");
                    tip += ")";
                }
                ImGui::SetTooltip("%s", tip.c_str());
            }

            // Per-button right-click menu. Opened manually (not BeginPopupContextItem) so it
            // works on a disabled button too — e.g. to delete one bound to a missing command.
            if (src >= 0) {
                std::string menuId = "##tbmenu";
                menuId += std::to_string(i);
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) &&
                    ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
                    ImGui::OpenPopup(menuId.c_str());
                }
                if (ImGui::BeginPopup(menuId.c_str())) {
                    RenderButtonContextMenu(cfg, src);
                    ImGui::EndPopup();
                }
            }
        }

        // Pillar 2 (#611): visible in-progress cue while the per-tracker append reload runs on a
        // worker (RefreshTrackerAppendCache → LoadPersistentViewsFromDisk off-thread). Without it
        // the bar silently shows the previous/empty append for the frame(s) until the load lands —
        // an invisible (sub-100ms-but-real) blocking gap pre-offload, now an invisible async gap.
        // The cue is submitted on the same frame the in-flight flag is true (cue-before-stall
        // ordering). The labelled-Button id is the bucket-E visible-cue test's findable anchor.
        if (trackerAppendLoadInFlight_) {
            ImGui::SameLine();
            ImGui::BeginDisabled();
            ImGui::SmallButton(ICON_FA_SPINNER "##tb-append-loading");
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip(
                    "%s", SmatchetLocalization::T("toolbar.append_loading", "Loading tracker toolbar buttons..."));
            }
        }

        // Right-click empty bar area → bar-level context menu (NoOpenOverItems defers to the
        // per-button menu above when the cursor is over a button).
        if (ImGui::BeginPopupContextWindow("##ToolbarCtx",
                                           ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
            if (ImGui::MenuItem(SmatchetLocalization::T("toolbar.menu.customize", "Customize Toolbar..."))) {
                requestEditorOpen_ = true;
            }
            if (ImGui::MenuItem(SmatchetLocalization::T("toolbar.menu.hide", "Hide Toolbar"))) {
                cfg.Toolbar.Visible = false;
                smatchet::config_save::EnqueueTrackerConfig(cfg);
            }
            ImGui::EndPopup();
        }
    }
    ImGui::End();
}

void SmatchetToolbarUi::RenderButtonContextMenu(TrackerConfig& cfg, int src) {
    std::vector<ToolbarButton>& buttons = cfg.Toolbar.Buttons;
    if (src < 0 || src >= static_cast<int>(buttons.size())) {
        return;
    }
    const int count = static_cast<int>(buttons.size());

    // Edit... defers selection to the editor (no save here); the other ops mutate the global
    // button list in place — the same swap/insert/erase the Customize editor uses — then persist.
    if (ImGui::MenuItem(SmatchetLocalization::T("toolbar.menu.edit", "Edit..."))) {
        requestEditorOpen_ = true;
        requestEditSelect_ = src;
    }
    // Only command buttons map to a rebindable keybinding; Lua/separator buttons have no
    // command id to bind. Latches the request for SmatchetUI to open the shared quick-bind modal.
    const ToolbarButton& clicked = buttons[src];
    if (clicked.Kind == ToolbarButtonKind::Command && !clicked.CommandId.empty()) {
        // A button whose args would not run gets no shortcut from here: the shortcut would copy those args
        // and be refused on every press.
        const bool argsOk = smatchet::toolbar_editor::ArgsTextRuns(clicked.ArgsJson);
        if (ImGui::MenuItem(SmatchetLocalization::T("cmdpalette.set_shortcut", "Set shortcut..."), nullptr, false,
                            argsOk)) {
            requestQuickBindCommandId_ = clicked.CommandId;
            requestQuickBindArgsJson_ = clicked.ArgsJson; // bind the button's real args, not "{}"
        }
        if (!argsOk && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", SmatchetLocalization::T("toolbar.menu.set_shortcut_bad_args",
                                                            "Fix this button's args in Customize Toolbar first."));
        }
    }
    ImGui::Separator();
    if (ImGui::MenuItem(SmatchetLocalization::T("toolbar.menu.move_left", "Move Left"), nullptr, false, src > 0)) {
        std::swap(buttons[src], buttons[src - 1]);
        smatchet::config_save::EnqueueTrackerConfig(cfg);
    }
    if (ImGui::MenuItem(SmatchetLocalization::T("toolbar.menu.move_right", "Move Right"), nullptr, false,
                        src < count - 1)) {
        std::swap(buttons[src], buttons[src + 1]);
        smatchet::config_save::EnqueueTrackerConfig(cfg);
    }
    if (ImGui::MenuItem(SmatchetLocalization::T("toolbar.menu.insert_separator", "Insert Separator"))) {
        ToolbarButton sep;
        sep.Kind = ToolbarButtonKind::Separator;
        buttons.insert(buttons.begin() + src + 1, sep); // after the clicked button
        smatchet::config_save::EnqueueTrackerConfig(cfg);
    }
    ImGui::Separator();
    if (ImGui::MenuItem(SmatchetLocalization::T("common.delete", "Delete"))) {
        buttons.erase(buttons.begin() + src);
        smatchet::config_save::EnqueueTrackerConfig(cfg);
    }
}

std::string SmatchetToolbarUi::TakeQuickBindRequest(std::string& argsJsonOut) {
    std::string id;
    id.swap(requestQuickBindCommandId_);
    if (!id.empty()) {
        argsJsonOut = requestQuickBindArgsJson_;
    }
    requestQuickBindArgsJson_ = "{}"; // reset the paired latch for the next request
    return id;
}

void SmatchetToolbarUi::SyncEditorOpenRequest(AppController& app, TrackerConfig& cfg) {
    if (!requestEditorOpen_) {
        return;
    }
    requestEditorOpen_ = false;
    editBuf_ = cfg.Toolbar;

    // Capture the active backend so Tracker scope edits the matching views bucket. The
    // right-click "Edit..." path preselects a global button, so the editor always opens in
    // Global scope; the user switches to Tracker scope explicitly.
    editScope_ = EditScope::Global;
    editHasTracker_ = false;
    editTrackerType_.clear();
    editTrackerKey_.clear();
    trackerEditBuf_.clear();
    trackerEditLoading_ = false;
    ++editorOpenCount_;
    const ITrackerBackend* be = app.GetTrackerBackend();
    if (be) {
        editTrackerType_ = be->Connectivity().GetTrackerType();
        editTrackerKey_ = ConfigManager::NormalizeViewsBackendKey(editTrackerType_);
        LoadEditorTrackerButtons(app);
    }

    if (requestEditSelect_ >= 0 && requestEditSelect_ < static_cast<int>(editBuf_.Buttons.size())) {
        selected_ = requestEditSelect_;
    } else {
        selected_ = editBuf_.Buttons.empty() ? -1 : 0;
    }
    requestEditSelect_ = -1;
    editorOpenedGlobal_ = editBuf_;
    editorOpenedTracker_ = trackerEditBuf_;
    removed_ = RemovedButton();
    caretToNewButton_ = false;
    pendingListFocus_ = -1; // a cursor move left over from the last editing session must not land in this one
    cmdNames_.clear();
    cmdTitles_.clear();
    cmdArgs_.clear();
    const std::vector<smatchet::cmd::Command> all = app.Commands().All();
    cmdNames_.reserve(all.size());
    cmdTitles_.reserve(all.size());
    cmdArgs_.reserve(all.size());
    for (const smatchet::cmd::Command& c : all) {
        cmdNames_.push_back(c.Name);
        cmdTitles_.push_back(c.Title);
        cmdArgs_.push_back(smatchet::toolbar_editor::CommandArgsSummary(c.Params));
    }
    argsCheckGlobal_.clear();
    argsCheckTracker_.clear();
    // WindowTitle appends "###SmatchetToolbarEditor" so the popup ID is stable across languages
    // (both OpenPopup and BeginPopupModal build the identical translated string).
    ImGui::OpenPopup(ToolbarEditorPopupTitle());
}

// The editor opens at once on the global list; the tracker's scope can be picked when its list is here. Nothing in it
// can have been edited before that, so the loaded list replaces an empty one.
void SmatchetToolbarUi::LoadEditorTrackerButtons(AppController& app) {
    const std::uint64_t opened = editorOpenCount_;
    const std::string key = editTrackerKey_;
    // Lifetime: as in RefreshTrackerAppendCache. Set after the launch, which can throw.
    app.LaunchBackgroundTask([this, &app, key, opened]() {
        std::vector<ToolbarButton> loaded;
        bool read = false;
        try {
            const PersistentViewsFile disk = ConfigManager::LoadPersistentViewsFromDisk();
            const auto it = disk.Backends.find(key);
            if (it != disk.Backends.end()) {
                loaded = it->second.ToolbarAppend;
            }
            read = smatchet::toolbar_editor::MayEditTrackerButtons(true, disk);
        } catch (const std::exception& ex) {
            LOG_WARN("Toolbar editor: the tracker's buttons could not be loaded: %s", ex.what());
        }
        app.PostCompletionToMainThread([this, opened, read, loaded]() {
            if (opened != editorOpenCount_) {
                return; // the editor was opened again; that opening has its own read
            }
            trackerEditLoading_ = false;
            editHasTracker_ = read;
            trackerEditBuf_ = loaded;
            editorOpenedTracker_ = loaded;
        });
    });
    trackerEditLoading_ = true;
}

SmatchetToolbarUi::EditorCtx SmatchetToolbarUi::DrawEditorScopeSelector() {
    const bool fa = SmatchetAreFaIconsLoaded();

    // Scope selector. Global scope edits the shared toolbar; Tracker scope edits the active
    // backend append list, shown on the bar after the global set. Switching resets selection.
    ImGui::TextUnformatted(SmatchetLocalization::T("toolbar.editor.scope", "Scope:"));
    ImGui::SameLine();
    if (ImGui::RadioButton(SmatchetLocalization::T("toolbar.editor.scope_global", "Global"),
                           editScope_ == EditScope::Global) &&
        editScope_ != EditScope::Global) {
        editScope_ = EditScope::Global;
        selected_ = editBuf_.Buttons.empty() ? -1 : 0;
    }
    ImGui::SameLine();
    {
        std::string trackerLabel =
            SmatchetLocalization::T("toolbar.editor.scope_tracker_none", "Current tracker: (none)");
        if (trackerEditLoading_) {
            trackerLabel = SmatchetLocalization::Format("toolbar.editor.scope_tracker_loading",
                                                        "Current tracker: %s (loading...)", editTrackerType_.c_str());
        } else if (editHasTracker_) {
            trackerLabel = SmatchetLocalization::Format("toolbar.editor.scope_tracker", "Current tracker: %s",
                                                        editTrackerType_.c_str());
        } else if (!editTrackerKey_.empty()) {
            trackerLabel = SmatchetLocalization::Format("toolbar.editor.scope_tracker_unreadable",
                                                        "Current tracker: %s (saved buttons could not be read)",
                                                        editTrackerType_.c_str());
        }
        trackerLabel += "##scopeTracker";
        if (!editHasTracker_) {
            ImGui::BeginDisabled();
        }
        if (ImGui::RadioButton(trackerLabel.c_str(), editScope_ == EditScope::Tracker) &&
            editScope_ != EditScope::Tracker) {
            editScope_ = EditScope::Tracker;
            selected_ = trackerEditBuf_.empty() ? -1 : 0;
        }
        if (!editHasTracker_) {
            ImGui::EndDisabled();
        }
    }

    const bool trackerScope = editScope_ == EditScope::Tracker;
    std::vector<ToolbarButton>& buttons = trackerScope ? trackerEditBuf_ : editBuf_.Buttons;
    if (trackerScope) {
        ImGui::TextDisabled("%s", SmatchetLocalization::Format("toolbar.editor.scope_tracker_hint",
                                                               "Appended for %s, shown after the global toolbar.",
                                                               editTrackerType_.c_str()));
    } else {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("toolbar.editor.scope_global_hint",
                                                          "Global toolbar, shown for every tracker."));
    }
    ImGui::Separator();
    return EditorCtx{buttons, trackerScope, fa};
}

bool SmatchetToolbarUi::MoveSelectedButton(std::vector<ToolbarButton>& buttons, int delta) {
    const int count = static_cast<int>(buttons.size());
    if (selected_ < 0 || selected_ >= count || (delta != -1 && delta != 1)) {
        return false;
    }
    const int dst = selected_ + delta;
    if (dst < 0 || dst >= count) {
        return false;
    }
    std::swap(buttons[static_cast<std::size_t>(selected_)], buttons[static_cast<std::size_t>(dst)]);
    selected_ = dst;
    pendingListFocus_ = dst;
    return true;
}

bool SmatchetToolbarUi::RemoveSelectedButton(std::vector<ToolbarButton>& buttons) {
    const int count = static_cast<int>(buttons.size());
    if (selected_ < 0 || selected_ >= count) {
        return false;
    }
    removed_.Button = buttons[static_cast<std::size_t>(selected_)];
    removed_.Index = selected_;
    removed_.Scope = editScope_;
    buttons.erase(buttons.begin() + selected_);
    selected_ = buttons.empty() ? -1 : (std::min)(selected_, static_cast<int>(buttons.size()) - 1);
    pendingListFocus_ = selected_;
    return true;
}

void SmatchetToolbarUi::RestoreRemovedButton(std::vector<ToolbarButton>& buttons) {
    if (removed_.Index < 0 || removed_.Scope != editScope_) {
        return;
    }
    const int at = (std::min)(removed_.Index, static_cast<int>(buttons.size()));
    buttons.insert(buttons.begin() + at, removed_.Button);
    selected_ = at;
    pendingListFocus_ = at;
    removed_ = RemovedButton();
}

void SmatchetToolbarUi::InsertNewButton(std::vector<ToolbarButton>& buttons, const ToolbarButton& b) {
    const int count = static_cast<int>(buttons.size());
    const int at = (selected_ >= 0 && selected_ < count) ? selected_ + 1 : count;
    buttons.insert(buttons.begin() + at, b);
    selected_ = at;
}

void SmatchetToolbarUi::DrawEditorActionRow(EditorCtx& ctx) {
    std::vector<ToolbarButton>& buttons = ctx.buttons;

    // Action row. With no button to select, the keyboard starts here.
    if (buttons.empty()) {
        smatchet::ui::DialogFocusHere(editorDialog_);
    }
    if (ImGui::Button(SmatchetLocalization::T("toolbar.editor.add_command", "Add command"))) {
        ToolbarButton b;
        b.Kind = ToolbarButtonKind::Command;
        b.Tooltip = NewButtonTooltip();
        InsertNewButton(buttons, b);
        caretToNewButton_ = true;
    }
    ImGui::SameLine();
    if (ImGui::Button(SmatchetLocalization::T("toolbar.editor.add_lua", "Add Lua"))) {
        ToolbarButton b;
        b.Kind = ToolbarButtonKind::Lua;
        b.Tooltip = SmatchetLocalization::T("toolbar.editor.new_lua_button", "New Lua button");
        InsertNewButton(buttons, b);
        caretToNewButton_ = true;
    }
    ImGui::SameLine();
    if (ImGui::Button(SmatchetLocalization::T("toolbar.editor.add_separator", "Add separator"))) {
        ToolbarButton b;
        b.Kind = ToolbarButtonKind::Separator;
        InsertNewButton(buttons, b);
    }

    const bool hasSel = selected_ >= 0 && selected_ < static_cast<int>(buttons.size());

    ImGui::SameLine();
    if (!hasSel) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Button(SmatchetLocalization::T("toolbar.editor.duplicate", "Duplicate")) && hasSel) {
        buttons.insert(buttons.begin() + selected_ + 1, buttons[selected_]);
        ++selected_;
    }
    ImGui::SameLine();
    if (ImGui::Button(SmatchetLocalization::T("common.delete", "Delete"))) {
        RemoveSelectedButton(buttons);
    }
    ImGui::SetItemTooltip(
        "%s",
        SmatchetLocalization::T("toolbar.editor.delete_key_hint",
                                "Also on the keyboard with the list focused: ui.list.remove (rebind it in Shortcuts)"));
    ImGui::SameLine();
    if (ImGui::Button(SmatchetLocalization::T("toolbar.editor.up", "Up"))) {
        MoveSelectedButton(buttons, -1);
    }
    ImGui::SetItemTooltip("%s",
                          SmatchetLocalization::T(
                              "toolbar.editor.up_key_hint",
                              "Also on the keyboard with the list focused: ui.list.move_up (rebind it in Shortcuts)"));
    ImGui::SameLine();
    if (ImGui::Button(SmatchetLocalization::T("toolbar.editor.down", "Down"))) {
        MoveSelectedButton(buttons, 1);
    }
    ImGui::SetItemTooltip(
        "%s", SmatchetLocalization::T(
                  "toolbar.editor.down_key_hint",
                  "Also on the keyboard with the list focused: ui.list.move_down (rebind it in Shortcuts)"));
    if (!hasSel) {
        ImGui::EndDisabled();
    }
    if (removed_.Index >= 0 && removed_.Scope == editScope_) {
        ImGui::SameLine();
        if (ImGui::Button(SmatchetLocalization::T("toolbar.editor.undo_delete", "Undo delete"))) {
            RestoreRemovedButton(buttons);
        }
    }

    ImGui::Separator();
}

void SmatchetToolbarUi::DrawEditorButtonList(EditorCtx& ctx) {
    std::vector<ToolbarButton>& buttons = ctx.buttons;

    // Left: button list (drag-drop reorder, confined to the active scope).
    ImGui::BeginChild("##tblist", ImVec2(240.0f, -ImGui::GetFrameHeightWithSpacing()), true);
    // The keyboard equivalents of the drag reorder below and of the Delete button: they act while this list
    // has the keyboard, on the selected row (Space or Enter selects the row under the keyboard cursor). ImGui's
    // own arrow navigation also fires on Alt+Up / Alt+Down and moves the cursor one row; the moved row takes
    // the cursor back below, so the two never leave it on a different row than the one that moved.
    // This frame's focus only: a mutation never rests on a flag from an earlier frame. Pressing Alt and Down in
    // the same frame can lose to ImGui's Alt-release menu-layer toggle (NavUpdateWindowing), which moves focus
    // off the list on the next frame; a person holds Alt before the arrow, which cancels the toggle.
    const bool listFocused = ImGui::IsWindowFocused();
    if (smatchet::ui::TakeGestureKey(smatchet::ui::GestureKey::ListMoveUp, listFocused)) {
        MoveSelectedButton(buttons, -1);
    }
    if (smatchet::ui::TakeGestureKey(smatchet::ui::GestureKey::ListMoveDown, listFocused)) {
        MoveSelectedButton(buttons, 1);
    }
    if (smatchet::ui::TakeGestureKey(smatchet::ui::GestureKey::ListRemove, listFocused)) {
        RemoveSelectedButton(buttons);
    }
    for (int i = 0; i < static_cast<int>(buttons.size()); ++i) {
        const std::string rowLabel = smatchet::toolbar_editor::EditorRowLabel(buttons[i], ctx.faLoaded);
        ImGui::PushID(i);
        // A row whose args would not run is drawn in the error colour and says so in words, so the row
        // that keeps Save disabled can be found without the mouse and without the colour.
        const bool badArgs = buttons[i].Kind == ToolbarButtonKind::Command &&
                             ArgsStatusAt(editScope_, static_cast<std::size_t>(i), buttons[i].ArgsJson) != kArgsOk;
        const std::string shownLabel = smatchet::toolbar_editor::EditorRowLabelWithArgsCue(
            rowLabel, badArgs,
            badArgs ? SmatchetLocalization::T("toolbar.editor.row_bad_args", "(args not valid)") : "");
        if (badArgs) {
            ImGui::PushStyleColor(ImGuiCol_Text, SmatchetTheme::GetActiveSemanticColors().ErrorText);
        }
        // The id is the row's place in the list (PushID above), not its label: the label changes as the
        // args go bad and good, and the row must stay the same item while it does.
        if (pendingListFocus_ == i) {
            ImGui::SetKeyboardFocusHere(); // the keyboard cursor follows the row it just moved or kept
            pendingListFocus_ = -1;
        } else if (i == selected_) {
            smatchet::ui::DialogFocusHere(editorDialog_); // the list takes the keyboard on open
        }
        if (ImGui::Selectable((shownLabel + "###row").c_str(), selected_ == i)) {
            selected_ = i;
        }
        if (badArgs) {
            ImGui::PopStyleColor();
        }
        smatchet::ui::touch::MarkLastItemAsTouchDragSurface(); // finger drag reorders the button
        // keyboard-equivalent: ui.list.move_up, ui.list.move_down
        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None)) {
            ImGui::SetDragDropPayload("SMATCHET_TB_BTN", &i, sizeof(int));
            ImGui::TextUnformatted(rowLabel.c_str());
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("SMATCHET_TB_BTN")) {
                const int src = *static_cast<const int*>(p->Data);
                if (src >= 0 && src < static_cast<int>(buttons.size()) && src != i) {
                    ToolbarButton moved = buttons[src];
                    buttons.erase(buttons.begin() + src);
                    const int dst = smatchet::toolbar_editor::DragDropDestIndex(src, i);
                    buttons.insert(buttons.begin() + dst, moved);
                    selected_ = dst;
                }
            }
            ImGui::EndDragDropTarget();
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
}

int SmatchetToolbarUi::ArgsStatusAt(EditScope scope, std::size_t i, const std::string& text) {
    std::vector<ArgsCheckEntry>& checks = scope == EditScope::Tracker ? argsCheckTracker_ : argsCheckGlobal_;
    if (checks.size() <= i) {
        checks.resize(i + 1);
    }
    ArgsCheckEntry& e = checks[i];
    if (!e.Computed || e.Text != text) {
        nlohmann::json unused;
        e.Status = static_cast<int>(smatchet::toolbar_editor::ParseToolbarArgsJson(text, unused));
        e.Text = text;
        e.Computed = true;
    }
    return e.Status;
}

// Lua buttons and separators are skipped: their args text is never sent anywhere.
int SmatchetToolbarUi::FirstInvalidArgsIndex(EditScope scope) {
    const std::vector<ToolbarButton>& buttons = ScopeButtons(scope);
    for (std::size_t i = 0; i < buttons.size(); ++i) {
        if (buttons[i].Kind == ToolbarButtonKind::Command && ArgsStatusAt(scope, i, buttons[i].ArgsJson) != kArgsOk) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool SmatchetToolbarUi::ScopeEdited(EditScope scope) const {
    if (scope == EditScope::Tracker) {
        return !smatchet::toolbar_editor::SameToolbarButtons(trackerEditBuf_, editorOpenedTracker_);
    }
    return editBuf_.Visible != editorOpenedGlobal_.Visible ||
           !smatchet::toolbar_editor::SameToolbarButtons(editBuf_.Buttons, editorOpenedGlobal_.Buttons);
}

void SmatchetToolbarUi::SaveEditedScopes(AppController& app, TrackerConfig& cfg) {
    if (ScopeEdited(EditScope::Global)) {
        cfg.Toolbar = editBuf_;
        smatchet::config_save::EnqueueTrackerConfig(cfg);
    }
    if (editHasTracker_ && ScopeEdited(EditScope::Tracker)) {
        // Pillar-2: offload the load-modify-save off the UI thread. The load + save stay
        // co-located on one task so they remain ordered (no intra-pair read-after-write
        // hazard) and only this backend's append list changes — its Views/ActiveViewId and
        // every other backend bucket are preserved. Capture the key + a BY-VALUE copy of the
        // edit buffer so no UI state is aliased across the worker thread. `&app`/`this` are
        // app-lifetime: ~AppController joins all LaunchBackgroundTask threads before member
        // destruction, and PostToMainThread no-ops after BeginShutdown(), so the
        // cache-invalidation hop is safe to drop on exit.
        const std::string trackerKey = editTrackerKey_;
        const std::vector<ToolbarButton> trackerAppend = trackerEditBuf_;
        app.LaunchBackgroundTask([&app, this, trackerKey, trackerAppend]() {
            PersistentViewsFile disk = ConfigManager::LoadPersistentViewsFromDisk();
            disk.Backends[trackerKey].ToolbarAppend = trackerAppend;
            ConfigManager::SavePersistentViewsToDisk(disk);
            app.PostCompletionToMainThread([this]() { trackerAppendCacheLoaded_ = false; });
        });
    }
}

int SmatchetToolbarUi::CommandIndex(const std::string& id) const {
    const auto it = std::find(cmdNames_.begin(), cmdNames_.end(), id);
    return it == cmdNames_.end() ? -1 : static_cast<int>(it - cmdNames_.begin());
}

// The command id field, and the button that opens the registry's command list: the shared filter list (type to
// find, Up / Down, Enter). A new Command button opens it with the caret in its filter.
void SmatchetToolbarUi::DrawEditorCommandPicker(ToolbarButton& b) {
    // DR23: std::string-backed — no truncation of a long command id.
    InputTextStdString(SmatchetLocalization::T("toolbar.editor.command_id", "Command id"), b.CommandId);
    if (smatchet::toolbar_editor::IsUnknownCommandId(b.CommandId, IsUiPseudoCommand(b.CommandId), cmdNames_)) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(SmatchetTheme::GetActiveSemanticColors().ErrorText, "%s",
                           SmatchetLocalization::T("toolbar.editor.unknown_command",
                                                   "No command has this id, so the button will not work."));
        ImGui::PopTextWrapPos();
    }
    const bool clicked = ImGui::Button(SmatchetLocalization::T("toolbar.editor.pick_command", "Pick a command..."));
    const bool forNewButton = TakeNewButtonCaret(caretToNewButton_);
    if (clicked || forNewButton) {
        ImGui::OpenPopup("##cmdpick");
    }
    if (forNewButton) {
        ImGui::SetNextWindowPos(ImVec2(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y));
    }
    ImGui::SetNextWindowSizeConstraints(ImVec2(ImGui::GetFontSize() * 28.0f, 0.0f), ImVec2(FLT_MAX, FLT_MAX));
    if (!ImGui::BeginPopup("##cmdpick")) {
        return;
    }
    std::vector<smatchet::dropdown::Item> items(cmdNames_.size());
    for (std::size_t i = 0; i < cmdNames_.size(); ++i) {
        items[i].Id = cmdNames_[i].c_str();
        items[i].Label = cmdNames_[i].c_str();
        items[i].Secondary = cmdTitles_[i].c_str();
        items[i].Checked = cmdNames_[i] == b.CommandId;
    }
    smatchet::dropdown::Options options;
    options.Hint = SmatchetLocalization::T("toolbar.editor.filter_commands", "Filter commands...");
    options.EmptyText = SmatchetLocalization::T("toolbar.editor.no_command_match", "No matching commands.");
    const smatchet::dropdown::Event event = smatchet::dropdown::DrawBody(items, options);
    if (event.Kind == smatchet::dropdown::EventKind::Picked) {
        const auto tooltipOf = [this](const std::string& id) {
            const int i = CommandIndex(id);
            return i < 0 ? std::string()
                         : smatchet::toolbar_editor::CommandTooltip(cmdTitles_[static_cast<std::size_t>(i)], id);
        };
        const std::string replaced = tooltipOf(b.CommandId);
        b.CommandId = event.Id;
        b.Tooltip =
            smatchet::toolbar_editor::TooltipAfterPick(b.Tooltip, NewButtonTooltip(), replaced, tooltipOf(b.CommandId));
    }
    ImGui::EndPopup();
}

// The args field, checked as it is typed. The red frame uses the status from before this frame's edit, so
// its push and pop always pair; the message under the field uses the status after the edit.
void SmatchetToolbarUi::DrawEditorArgsField(ToolbarButton& b) {
    const std::size_t idx = static_cast<std::size_t>(selected_);
    const bool badBefore = ArgsStatusAt(editScope_, idx, b.ArgsJson) != kArgsOk;
    const ImVec4 errCol = SmatchetTheme::GetActiveSemanticColors().ErrorText;
    if (badBefore) {
        // A frame border is drawn only at a size above zero, and the theme leaves it at zero.
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_Border, errCol);
    }
    // DR23: std::string-backed — no truncation of a long args-JSON payload.
    SmatchetInput::TextOptions options;
    options.hint = "{\"key\": \"value\"}";
    SmatchetInput::Text(SmatchetLocalization::T("toolbar.editor.args_json", "Args (JSON)"), b.ArgsJson, options);
    if (badBefore) {
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
    }
    const int status = ArgsStatusAt(editScope_, idx, b.ArgsJson);
    if (status != kArgsOk) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(errCol, "%s", ArgsStatusMessage(status));
        ImGui::PopTextWrapPos();
    }
    const int command = CommandIndex(b.CommandId);
    if (command >= 0) {
        const std::string& args = cmdArgs_[static_cast<std::size_t>(command)];
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled(
            "%s", args.empty() ? SmatchetLocalization::T("toolbar.editor.no_args", "This command takes no args.")
                               : SmatchetLocalization::Format("toolbar.editor.args_taken", "Takes: %s", args.c_str()));
        ImGui::PopTextWrapPos();
    }
}

void SmatchetToolbarUi::DrawEditorFieldEditor(EditorCtx& ctx) {
    std::vector<ToolbarButton>& buttons = ctx.buttons;
    const bool fa = ctx.faLoaded;

    // Right: field editor for the selected button.
    ImGui::BeginChild("##tbedit", ImVec2(0.0f, -ImGui::GetFrameHeightWithSpacing()), true);
    if (selected_ >= 0 && selected_ < static_cast<int>(buttons.size())) {
        ToolbarButton& b = buttons[selected_];
        const char* kinds[] = {SmatchetLocalization::T("toolbar.kind.command", "Command"),
                               SmatchetLocalization::T("toolbar.kind.lua", "Lua"),
                               SmatchetLocalization::T("toolbar.kind.separator", "Separator")};
        int k = static_cast<int>(b.Kind);
        if (ImGui::Combo(SmatchetLocalization::T("toolbar.editor.kind", "Kind"), &k, kinds, 3)) {
            b.Kind = static_cast<ToolbarButtonKind>(k);
        }

        if (b.Kind != ToolbarButtonKind::Separator) {
            if (InputTextStdString(SmatchetLocalization::T("toolbar.editor.icon_name", "Icon name"), b.IconName)) {
                b.IconGlyph = SmatchetToolbarIconGlyph(b.IconName);
            }
            ImGui::SameLine();
            if (ImGui::Button(SmatchetLocalization::T("toolbar.editor.pick", "Pick..."))) {
                iconPicker_.Open();
            }
            {
                std::string pn;
                std::string pg;
                if (iconPicker_.Draw(pn, pg)) {
                    b.IconName = pn;
                    b.IconGlyph = pg;
                }
            }
            const std::string g = GlyphFor(b);
            if (fa && !g.empty()) {
                ImGui::SameLine();
                ImGui::TextUnformatted(g.c_str());
            }
            if (smatchet::toolbar_editor::IconNameMatchesNoIcon(b.IconName, g)) {
                ImGui::TextDisabled(
                    "%s", SmatchetLocalization::T("toolbar.editor.no_such_icon", "No such icon. Pick... lists them."));
            }

            // DR23: std::string-backed — no truncation of a long tooltip.
            if (b.Kind == ToolbarButtonKind::Lua) {
                if (TakeNewButtonCaret(caretToNewButton_)) {
                    ImGui::SetKeyboardFocusHere();
                }
            }
            InputTextStdString(SmatchetLocalization::T("toolbar.editor.tooltip", "Tooltip"), b.Tooltip);
        }

        if (b.Kind == ToolbarButtonKind::Command) {
            DrawEditorCommandPicker(b);
            DrawEditorArgsField(b);
        } else if (b.Kind == ToolbarButtonKind::Lua) {
            // DR23: std::string-backed — no truncation of a >2 KB Lua script.
            InputTextMultilineStdString(SmatchetLocalization::T("toolbar.editor.lua_code", "Lua code"), b.LuaCode,
                                        ImVec2(-1.0f, 120.0f));
        } else {
            ImGui::TextDisabled("%s",
                                SmatchetLocalization::T("toolbar.editor.separator_hint", "Separator (no settings)."));
        }
    } else {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("toolbar.editor.select_hint", "Select or add a button."));
    }
    ImGui::EndChild();
}

void SmatchetToolbarUi::DrawEditorFooter(AppController& app, EditorCtx& ctx, TrackerConfig& cfg) {
    // Footer. "Show toolbar" is a global-only setting (per-tracker visibility deferred), so in
    // Tracker scope a hint anchors the line instead.
    if (ctx.trackerScope) {
        ImGui::TextDisabled(
            "%s", SmatchetLocalization::T("toolbar.editor.visibility_hint", "Visibility follows the global scope."));
    } else {
        ImGui::Checkbox(SmatchetLocalization::T("toolbar.editor.show_toolbar", "Show toolbar"), &editBuf_.Visible);
    }
    // Right-aligned: Save is as wide as its label plus the key it names, Cancel a fixed 90 px.
    const char* saveLabel = SmatchetLocalization::T("common.save", "Save");
    const ImGuiStyle& style = ImGui::GetStyle();
    const float saveWidth =
        smatchet::submitkeys::ComputeKeyHintButtonLayout(ImGui::CalcTextSize(saveLabel).x,
                                                         ImGui::CalcTextSize(smatchet::ui::CtrlEnterKeyName()).x,
                                                         ImGui::GetFontSize(), style.FramePadding.x, 90.0f)
            .Width;
    ImGui::SameLine(ImGui::GetWindowWidth() - (saveWidth + style.ItemSpacing.x + 90.0f + style.WindowPadding.x));
    // Save waits while a Command button in a list being saved has args that would not run: the list on screen
    // first, then the other scope's when it was edited too. The tooltip names the row; a disabled item reports
    // a hover only when asked with AllowWhenDisabled.
    const EditScope otherScope = ctx.trackerScope ? EditScope::Global : EditScope::Tracker;
    EditScope badScope = editScope_;
    int firstBadArgs = FirstInvalidArgsIndex(editScope_);
    if (firstBadArgs < 0 && ScopeEdited(otherScope)) {
        badScope = otherScope;
        firstBadArgs = FirstInvalidArgsIndex(otherScope);
    }
    ImGui::BeginDisabled(firstBadArgs >= 0);
    const bool saveClicked =
        smatchet::ui::KeyHintButton(saveLabel, smatchet::ui::CtrlEnterKeyName(), ImVec2(90.0f, 0.0f));
    ImGui::EndDisabled();
    const bool savePressed = saveClicked || (ctx.submit && firstBadArgs < 0);
    if (firstBadArgs >= 0 && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) {
        const std::string rowLabel = smatchet::toolbar_editor::EditorRowLabel(
            ScopeButtons(badScope)[static_cast<std::size_t>(firstBadArgs)], ctx.faLoaded);
        const char* tip =
            badScope == editScope_
                ? SmatchetLocalization::Format(
                      "toolbar.editor.save_blocked_args_row",
                      "Row %d (%s) has args that are not a valid JSON object. Fix them to save.", firstBadArgs + 1,
                      rowLabel.c_str())
                : SmatchetLocalization::Format("toolbar.editor.save_blocked_args_other_scope",
                                               "In the other scope, row %d (%s) has args that are not a valid JSON "
                                               "object. Fix them to save.",
                                               firstBadArgs + 1, rowLabel.c_str());
        ImGui::SetTooltip("%s", tip);
    }
    if (savePressed) {
        SaveEditedScopes(app, cfg);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button(SmatchetLocalization::T("common.cancel", "Cancel"), ImVec2(90.0f, 0.0f))) {
        if (editorUnchanged_) {
            ImGui::CloseCurrentPopup();
        } else {
            discardAskPending_ = true;
        }
    }
}

// "Discard changes?" over the editor: Discard (red) closes the editor and drops the edits, Keep (the
// keyboard's default, and Esc) goes back to them. Drawn inside the editor's popup so it stacks above it.
void SmatchetToolbarUi::DrawEditorDiscardQuestion() {
    const char* popupId =
        SmatchetLocalization::WindowTitle("toolbar.editor.discard_title", "Discard changes?", "SmatchetToolbarDiscard");
    if (discardAskPending_) {
        discardAskPending_ = false;
        ImGui::OpenPopup(popupId);
    }
    // SMATCHET_DEVIATION(rule=duplication; reason=a second call site of the shared smatchet::ui::DiscardQuestion (the long-text editor's is the other), differing only in its strings and what follows the pick; owner=ui; revisit=2027-06-30)
    const smatchet::dialogkeys::ConfirmPick pick = smatchet::ui::DiscardQuestion(
        discardDialog_, popupId,
        SmatchetLocalization::T("toolbar.editor.discard_body",
                                "Close the editor and drop the changes made to the toolbar?"),
        SmatchetLocalization::T("common.discard", "Discard"),
        SmatchetLocalization::T("common.keep_editing", "Keep editing"));
    if (pick == smatchet::dialogkeys::ConfirmPick::Primary) {
        ImGui::CloseCurrentPopup(); // the editor itself; nothing was written, so its edits are dropped
    }
}

void SmatchetToolbarUi::RenderEditor(AppController& app, TrackerConfig& cfg) {
    SyncEditorOpenRequest(app, cfg);

    ImGui::SetNextWindowSize(ImVec2(620.0f, 460.0f), ImGuiCond_Appearing);
    if (!smatchet::ui::BeginDialog(editorDialog_, ToolbarEditorPopupTitle(), nullptr,
                                   ImGuiWindowFlags_NoSavedSettings)) {
        return;
    }
    const bool unchanged = !ScopeEdited(EditScope::Global) && !ScopeEdited(EditScope::Tracker);
    editorUnchanged_ = unchanged;
    const smatchet::ui::DialogKeys keys = smatchet::ui::DialogReadKeys(editorDialog_, unchanged);
    // With an edit made, Esc first leaves a field; with no field to leave it asks before a reorder, a delete
    // or an icon pick is thrown away, the way Cancel does.
    if (keys.Esc == smatchet::dialogkeys::EscapeAction::Cancel) {
        if (unchanged) {
            ImGui::CloseCurrentPopup();
        } else {
            discardAskPending_ = true;
        }
    }

    EditorCtx ctx = DrawEditorScopeSelector();
    ctx.submit = keys.Submit;
    DrawEditorActionRow(ctx);
    DrawEditorButtonList(ctx);
    ImGui::SameLine();
    DrawEditorFieldEditor(ctx);
    DrawEditorFooter(app, ctx, cfg);
    DrawEditorDiscardQuestion();
    smatchet::ui::EndDialog(editorDialog_);
}
