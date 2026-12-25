#ifndef SMATCHET_UI_TOOLBAR_UI_DETAIL_H
#define SMATCHET_UI_TOOLBAR_UI_DETAIL_H

// Pure (ImGui-free) helpers extracted from SmatchetToolbarUi so the draw bodies
// stay layout-only and the value-formatting / index math / shortcut resolution is
// bucket-A testable. See docs/plans/shipped/decompose-top-20-monoliths.md.

#include <algorithm>
#include <cstddef>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "Commands/Command.h"         // ParamSpec
#include "Config/ConfigManager.h"     // PersistentViewsFile
#include "Config/KeybindingsConfig.h" // BoundHotkeyDisplayAll — tooltip shortcut resolution
#include "Config/ToolbarConfig.h"
#include "Json/BoundedJsonParse.h"
#include "Ui/SmatchetIconPickerUi.h" // SmatchetToolbarIconGlyph

namespace smatchet {
namespace toolbar_editor {

// Label shown for one button row in the editor's left-hand list. Separators get a
// fixed marker; real buttons get an icon prefix (a FontAwesome glyph when loaded,
// otherwise a bracket placeholder) plus the tooltip, the command id, or a fallback.
inline std::string EditorRowLabel(const ToolbarButton& b, bool faLoaded) {
    if (b.Kind == ToolbarButtonKind::Separator) {
        return "--- separator ---";
    }
    const std::string glyph = b.IconGlyph.empty() ? SmatchetToolbarIconGlyph(b.IconName) : b.IconGlyph;
    std::string label = (faLoaded && !glyph.empty()) ? (glyph + "  ") : std::string("[ ]  ");
    if (!b.Tooltip.empty()) {
        label += b.Tooltip;
    } else if (!b.CommandId.empty()) {
        label += b.CommandId;
    } else {
        label += "(unset)";
    }
    return label;
}

// The row label as the editor's list draws it. A row whose args would not run carries `cue` in words,
// next to the error colour, so it can be told apart without the colour.
inline std::string EditorRowLabelWithArgsCue(const std::string& rowLabel, bool badArgs, const std::string& cue) {
    if (!badArgs || cue.empty()) {
        return rowLabel;
    }
    return rowLabel + "  " + cue;
}

// Destination index for a drag-drop reorder that erases `src` then inserts before
// the original target `dst`. Erasing an earlier element shifts the target left by
// one, so the insert position is dst-1 when src precedes dst, dst otherwise.
inline int DragDropDestIndex(int src, int dst) { return (src < dst) ? (dst - 1) : dst; }

// True when two button lists would save the same: the editor holds no edits while its list equals the one
// it opened with, so Esc closes it in one press (Ui/DialogKeysPure.h ResolveEscape `nothingTyped`).
inline bool SameToolbarButtons(const std::vector<ToolbarButton>& a, const std::vector<ToolbarButton>& b) {
    // Every field a button saves; a field added to ToolbarButton belongs here too.
    const auto saved = [](const ToolbarButton& t) {
        return std::tie(t.Kind, t.IconName, t.IconGlyph, t.Tooltip, t.CommandId, t.ArgsJson, t.LuaCode);
    };
    return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                      [&saved](const ToolbarButton& x, const ToolbarButton& y) { return saved(x) == saved(y); });
}

// Shortcut text for one toolbar button's hover tooltip: every combo bound to the
// button's OWN (CommandId, ArgsJson) identity — the very pair DispatchButton
// dispatches. The args matter: BoundHotkeyDisplayAll matches args semantically and
// has NO command-id-only fallback, so resolving against a hardcoded "{}" returned
// nothing for a button bound with non-default args (e.g. `view.sidebar.primary
// {"action":"toggle"}`) and the tooltip silently lost its shortcut. Empty for
// separators, Lua buttons, an unset command id, or an unbound command.
inline std::string ToolbarButtonShortcutDisplay(const std::vector<Keybinding>& bindings, const ToolbarButton& b) {
    if (b.Kind != ToolbarButtonKind::Command || b.CommandId.empty()) {
        return std::string();
    }
    return BoundHotkeyDisplayAll(bindings, b.CommandId, b.ArgsJson);
}

// `s` without leading and trailing ASCII whitespace.
inline std::string TrimAscii(const std::string& s) {
    const auto isSpace = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && isSpace(s[b])) {
        ++b;
    }
    while (e > b && isSpace(s[e - 1])) {
        --e;
    }
    return s.substr(b, e - b);
}

// What a toolbar button's args text is, for the editor's check and for the click on the bar.
enum class ArgsJsonStatus { Ok = 0, Invalid = 1, TooLarge = 2, TooDeep = 3, NotObject = 4 };

// Parses `text` as a toolbar button's args. Empty or whitespace-only text is Ok and means {}. Anything else
// must be a JSON object: the command registry swaps any other JSON value for {} without saying so, which
// runs the command with different args than the button shows. On Ok `out` holds the object; on every other
// status it is {}.
inline ArgsJsonStatus ParseToolbarArgsJson(const std::string& text, nlohmann::json& out) {
    out = nlohmann::json::object();
    const std::string trimmed = TrimAscii(text);
    if (trimmed.empty()) {
        return ArgsJsonStatus::Ok;
    }
    std::string err;
    nlohmann::json parsed = smatchet::json_safe::ParseBounded(trimmed, err);
    if (!err.empty()) {
        if (err == smatchet::json_safe::TooLargeError()) {
            return ArgsJsonStatus::TooLarge;
        }
        if (err == smatchet::json_safe::OverflowError()) {
            return ArgsJsonStatus::TooDeep;
        }
        return ArgsJsonStatus::Invalid;
    }
    if (!parsed.is_object()) {
        return ArgsJsonStatus::NotObject;
    }
    out = std::move(parsed);
    return ArgsJsonStatus::Ok;
}

// True when args text would run: it is empty, or a JSON object within the parser's caps. "{}" is the
// usual text, so it is answered without a parse; this is asked per row and per frame.
inline bool ArgsTextRuns(const std::string& text) {
    if (text.empty() || text == "{}") {
        return true;
    }
    nlohmann::json unused;
    return ParseToolbarArgsJson(text, unused) == ArgsJsonStatus::Ok;
}

// The tooltip a picked command gives its button: its title, or its id when it has none.
inline std::string CommandTooltip(const std::string& title, const std::string& commandId) {
    return title.empty() ? commandId : title;
}

// A button's tooltip once a command is picked for it: the command's own replaces an empty tooltip, the placeholder and
// what the command picked before gave it (`replaced`, empty when there was none). Text the user typed stays (audit
// #126).
inline std::string TooltipAfterPick(const std::string& current, const std::string& placeholder,
                                    const std::string& replaced, const std::string& picked) {
    if (!TrimAscii(current).empty() && current != placeholder && current != replaced) {
        return current;
    }
    return picked;
}

// Whether a typed command id names no command (audit #124). An empty id is not reported: nothing was typed yet.
inline bool IsUnknownCommandId(const std::string& id, bool isUiPseudoCommand, const std::vector<std::string>& names) {
    return !id.empty() && !isUiPseudoCommand && std::find(names.begin(), names.end(), id) == names.end();
}

// The parameters a command takes, for the line under the args field: "id (required), action: toggle | show"
// (audit #123). Empty when it takes none.
inline std::string CommandArgsSummary(const std::vector<smatchet::cmd::ParamSpec>& params) {
    std::string out;
    for (const smatchet::cmd::ParamSpec& p : params) {
        out += out.empty() ? "" : ", ";
        out += p.Name;
        if (p.Required) {
            out += " (required)";
        }
        for (std::size_t i = 0; i < p.Enum.size(); ++i) {
            out += (i == 0 ? ": " : " | ") + p.Enum[i];
        }
    }
    return out;
}

// The editor's icon-name line says "No such icon" when a name is typed that resolves to no glyph (audit #125).
inline bool IconNameMatchesNoIcon(const std::string& iconName, const std::string& glyph) {
    return !TrimAscii(iconName).empty() && glyph.empty();
}

/// Whether the editor may offer the tracker's own buttons. Not when the views file they are in could not be read: the
/// list would start empty, and saving it would replace the user's buttons (#2898).
inline bool MayEditTrackerButtons(bool trackerConnected, const PersistentViewsFile& loaded) {
    return trackerConnected && !loaded.FromUnreadableFile;
}

} // namespace toolbar_editor
} // namespace smatchet

#endif // SMATCHET_UI_TOOLBAR_UI_DETAIL_H
