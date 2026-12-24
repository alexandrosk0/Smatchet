// Keyboard equivalents for pointer gestures (see GestureKeyCommands.h). Every handler hops to the UI
// thread: the latch and the dock tree are UI-thread state.

#include "Commands/GestureKeyCommands.h"

#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/MainThreadDispatch.h"
#include "SmatchetUiSession.h"
#include "Ui/GestureKeys.h"
#include "Ui/SmatchetBottomPanelDrag.h"

#include <algorithm>
#include <string>
#include <utility>

#include <imgui.h>
#include <nlohmann/json.hpp>

namespace smatchet {
namespace cmd {

namespace {

void RegisterFocusScoped(CommandRegistry& reg, IMainThreadPoster& app, const char* name, const char* title,
                         const char* summary, ui::GestureKey key) {
    Command c;
    c.Name = name;
    c.Category = "ui";
    c.Title = title;
    c.Summary = summary;
    c.Description = std::string(summary) +
                    "\nActs only on the list, splitter or table that has keyboard focus; with none focused, nothing "
                    "happens.\nReturns: {\"posted\": true}.";
    c.Destructive = false;
    c.Idempotent = false; // each call is one more step
    c.AsyncSafe = true;
    c.Handler = [&app, key](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
        return RunOnUiThreadAsCommandResult(app, [key]() {
            ui::PostGestureKey(key);
            nlohmann::json out;
            out["posted"] = true;
            return CommandResult::Success(std::move(out));
        });
    };
    reg.Register(std::move(c));
}

bool ParsePanelTarget(const std::string& name, SmatchetBottomPanelDrag::PanelTarget& out) {
    if (name.empty() || name == "focused") {
        out = SmatchetBottomPanelDrag::PanelTarget::Focused;
    } else if (name == "bottom") {
        out = SmatchetBottomPanelDrag::PanelTarget::Bottom;
    } else if (name == "primary") {
        out = SmatchetBottomPanelDrag::PanelTarget::Primary;
    } else if (name == "secondary") {
        out = SmatchetBottomPanelDrag::PanelTarget::Secondary;
    } else {
        return false;
    }
    return true;
}

void RegisterPanelNudge(CommandRegistry& reg, IMainThreadPoster& app, const char* name, const char* title,
                        const char* summary, float direction) {
    Command c;
    c.Name = name;
    c.Category = "view";
    c.Title = title;
    c.Summary = summary;
    c.Description = std::string(summary) +
                    "\nOne step is two lines of the UI font. The size is clamped and saved with the layout, as a "
                    "splitter drag is.\nReturns: {\"resized\": true, \"panel\": \"bottom|primary|secondary\", "
                    "\"extent\": <px>}, or "
                    "{\"resized\": false, \"reason\": ...} when \"focused\" finds no panel.";
    c.Destructive = false;
    c.Idempotent = false;
    c.AsyncSafe = true;
    {
        ParamSpec p;
        p.Name = "panel";
        p.Type = ParamType::String;
        p.Description = "Which panel: \"focused\" (the one holding the focused window), \"bottom\", "
                        "\"primary\" or \"secondary\".";
        p.Default = std::make_shared<nlohmann::json>("focused");
        p.Enum = {"focused", "bottom", "primary", "secondary"};
        c.Params.push_back(std::move(p));
    }
    c.Handler = [&app, direction](const nlohmann::json& args, const CommandContext& /*ctx*/) {
        const std::string panel =
            args.is_object() ? args.value("panel", std::string("focused")) : std::string("focused");
        SmatchetBottomPanelDrag::PanelTarget target = SmatchetBottomPanelDrag::PanelTarget::Focused;
        if (!ParsePanelTarget(panel, target)) {
            return CommandResult::Failure(ErrorCode::ValidationError,
                                          "panel must be one of: focused, bottom, primary, secondary.");
        }
        return RunOnUiThreadAsCommandResult(app, [target, direction]() {
            const float step = SmatchetBottomPanelDrag::KeyboardNudgeStepPx();
            const SmatchetBottomPanelDrag::PanelNudgeResult r =
                SmatchetBottomPanelDrag::NudgePanelExtent(g_ui, target, direction * step);
            if (!r.Ok && r.NoFocusedPanel) {
                // The default chord with the keyboard in the grid or a dialog: nothing to resize is the normal
                // case, not a failure worth a warning on every press and key repeat.
                nlohmann::json none;
                none["resized"] = false;
                none["reason"] = r.Error;
                return CommandResult::Success(std::move(none));
            }
            if (!r.Ok) {
                return CommandResult::Failure(ErrorCode::ValidationError, r.Error);
            }
            nlohmann::json out;
            out["resized"] = true;
            out["panel"] = r.Panel;
            out["extent"] = r.ExtentPx;
            return CommandResult::Success(std::move(out));
        });
    };
    reg.Register(std::move(c));
}

void RegisterColumnKey(CommandRegistry& reg, IMainThreadPoster& app, const char* name, const char* title,
                       const char* summary, GridColumnRequest::Op op) {
    Command c;
    c.Name = name;
    c.Category = "grid";
    c.Title = title;
    c.Summary = summary;
    c.Description = std::string(summary) +
                    "\nActs on the focused grid pane, on \"column\" or else on the active cell's column while the "
                    "grid has the keyboard. The first column stays put. The order and width are saved with the view, "
                    "as a header drag is.\nReturns: {\"requested\": true}.";
    c.Destructive = false;
    c.Idempotent = false; // each call is one more step
    c.AsyncSafe = true;
    {
        ParamSpec p;
        p.Name = "column";
        p.Type = ParamType::String;
        p.Description = "Column key (\"id\" or \"field:<id>\"); empty = the active cell's column.";
        p.Default = std::make_shared<nlohmann::json>("");
        c.Params.push_back(std::move(p));
    }
    c.Handler = [&app, op](const nlohmann::json& args, const CommandContext& /*ctx*/) {
        const std::string column = args.is_object() ? args.value("column", std::string()) : std::string();
        return RunOnUiThreadAsCommandResult(app, [op, column]() {
            GridPane& pane = g_ui.focusedPane();
            const std::vector<std::string>& drawn = pane.lastDrawnColumnKeys;
            if (!column.empty() && std::find(drawn.begin(), drawn.end(), column) == drawn.end()) {
                return CommandResult::Failure(ErrorCode::ValidationError,
                                              "The focused grid pane draws no column \"" + column + "\".");
            }
            pane.columnRequest.Kind = op;
            pane.columnRequest.Column = column;
            pane.columnRequest.Frame = ImGui::GetFrameCount();
            nlohmann::json out;
            out["requested"] = true;
            return CommandResult::Success(std::move(out));
        });
    };
    reg.Register(std::move(c));
}

void RegisterSortEdit(CommandRegistry& reg, IMainThreadPoster& app) {
    Command c;
    c.Name = "grid.sort.edit";
    c.Category = "grid";
    c.Title = "Edit Sort Rules";
    c.Summary = "Open the Sort By popup of the focused grid pane.";
    c.Description = c.Summary + "\nReturns: {\"requested\": true}.";
    c.Destructive = false;
    c.Idempotent = true;
    c.AsyncSafe = true;
    c.Handler = [&app](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) {
        return RunOnUiThreadAsCommandResult(app, []() {
            g_ui.focusedPane().sortPopupRequestFrame = ImGui::GetFrameCount();
            nlohmann::json out;
            out["requested"] = true;
            return CommandResult::Success(std::move(out));
        });
    };
    reg.Register(std::move(c));
}

} // namespace

void RegisterGestureKeyCommands(CommandRegistry& reg, IMainThreadPoster& app) {
    if (reg.HasExact("ui.list.move_up")) {
        return;
    }
    RegisterFocusScoped(reg, app, "ui.list.move_up", "Move Row Up",
                        "Move the selected row of the focused list up one place.", ui::GestureKey::ListMoveUp);
    RegisterFocusScoped(reg, app, "ui.list.move_down", "Move Row Down",
                        "Move the selected row of the focused list down one place.", ui::GestureKey::ListMoveDown);
    RegisterFocusScoped(reg, app, "ui.list.remove", "Remove Row",
                        "Remove the selected row of the focused list, as its Delete button does.",
                        ui::GestureKey::ListRemove);
    RegisterFocusScoped(reg, app, "ui.splitter.grow", "Grow First Pane",
                        "Move the divider of the splitter in the focused window down or right.",
                        ui::GestureKey::SplitterGrow);
    RegisterFocusScoped(reg, app, "ui.splitter.shrink", "Shrink First Pane",
                        "Move the divider of the splitter in the focused window up or left.",
                        ui::GestureKey::SplitterShrink);
    RegisterFocusScoped(reg, app, "ui.table.column_grow", "Widen Table Column",
                        "Make the focused column of the focused table wider by one step.",
                        ui::GestureKey::TableColumnGrow);
    RegisterFocusScoped(reg, app, "ui.table.column_shrink", "Narrow Table Column",
                        "Make the focused column of the focused table narrower by one step.",
                        ui::GestureKey::TableColumnShrink);
    RegisterPanelNudge(reg, app, "view.panel.grow", "Grow Panel",
                       "Make the bottom panel or a side bar bigger by one step.", 1.0f);
    RegisterPanelNudge(reg, app, "view.panel.shrink", "Shrink Panel",
                       "Make the bottom panel or a side bar smaller by one step.", -1.0f);
    RegisterColumnKey(reg, app, "grid.column.move_left", "Move Column Left", "Move a grid column one place left.",
                      GridColumnRequest::Op::MoveLeft);
    RegisterColumnKey(reg, app, "grid.column.move_right", "Move Column Right", "Move a grid column one place right.",
                      GridColumnRequest::Op::MoveRight);
    RegisterColumnKey(reg, app, "grid.column.narrow", "Narrow Column", "Make a grid column narrower by one step.",
                      GridColumnRequest::Op::Narrow);
    RegisterColumnKey(reg, app, "grid.column.widen", "Widen Column", "Make a grid column wider by one step.",
                      GridColumnRequest::Op::Widen);
    RegisterSortEdit(reg, app);
}

} // namespace cmd
} // namespace smatchet
