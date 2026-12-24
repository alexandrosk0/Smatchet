#ifndef SMATCHET_COMMANDS_PALETTE_ROWS_PURE_H
#define SMATCHET_COMMANDS_PALETTE_ROWS_PURE_H

// Decisions behind the command palette's rows that need no ImGui: which developer commands a query lists,
// and how one row shares its width between title, summary, command id and shortcut.

#include "Commands/Command.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace smatchet {
namespace cmd {

/// True when the palette lists a `Command::DeveloperOnly` command for the text typed so far: only once the text
/// is the start of its dotted id, dot included ("debug.", "scenario.run"). Ordinary words never bring one up.
inline bool PaletteQueryNamesCommandId(const std::string& typed, const std::string& commandId) {
    const std::size_t first = typed.find_first_not_of(' ');
    if (first == std::string::npos) {
        return false;
    }
    const std::size_t len = typed.find_last_not_of(' ') - first + 1U;
    if (typed.find('.', first) == std::string::npos || len > commandId.size()) {
        return false;
    }
    const auto lower = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; };
    for (std::size_t i = 0; i < len; ++i) {
        if (lower(typed[first + i]) != lower(commandId[i])) {
            return false;
        }
    }
    return true;
}

/// True when picking `cmd` in the palette must ask for arguments first: the handler would refuse a call without any.
inline bool NeedsArgForm(const Command& cmd) {
    return (cmd.NeedsAnyParam && !cmd.Params.empty()) ||
           std::any_of(cmd.Params.begin(), cmd.Params.end(), [](const ParamSpec& p) { return p.Required; });
}

/// What the argument form still needs before it may run, for "Fill in: ..."; empty when it may. `filled[i]` says
/// whether the field of `cmd.Params[i]` holds a value.
inline std::string MissingArgs(const Command& cmd, const std::vector<bool>& filled) {
    std::string missing;
    std::string any;
    for (std::size_t i = 0; i < cmd.Params.size(); ++i) {
        const ParamSpec& p = cmd.Params[i];
        any += (any.empty() ? "" : " / ") + p.Name;
        if (p.Required && (i >= filled.size() || !filled[i])) {
            missing += (missing.empty() ? "" : ", ") + p.Name;
        }
    }
    const bool anyFilled = std::find(filled.begin(), filled.end(), true) != filled.end();
    return missing.empty() && cmd.NeedsAnyParam && !anyFilled ? any : missing;
}

/// Natural widths of one row's parts, in pixels. `Combo` is 0 for a command without a shortcut.
struct PaletteRowWidths {
    float Row = 0.0f;
    float Title = 0.0f;
    float Summary = 0.0f;
    float Id = 0.0f;
    float Combo = 0.0f;
    float TextGap = 0.0f; ///< between title and summary
    float IdGap = 0.0f;   ///< between the summary and the id, and between the id and the shortcut
};

/// Where each part goes, from the row's left edge. A part whose width is below its natural one is drawn
/// shortened; a width of 0 means it is left out.
struct PaletteRowLayout {
    float TitleW = 0.0f;
    float SummaryX = 0.0f;
    float SummaryW = 0.0f;
    float IdX = 0.0f;
    float IdW = 0.0f;
    float ComboX = 0.0f;
};

/// The shortcut keeps its place at the right end, then the title, then the id; the summary takes what is left.
/// A row with room for everything is laid out at the natural widths.
inline PaletteRowLayout LayoutPaletteRow(const PaletteRowWidths& w) {
    PaletteRowLayout out;
    out.ComboX = (std::max)(0.0f, w.Row - w.Combo);
    const float room = (std::max)(0.0f, w.Combo > 0.0f ? out.ComboX - w.IdGap : w.Row);
    out.TitleW = (std::min)(w.Title, room);
    out.SummaryX = out.TitleW + w.TextGap;
    const float afterTitle = (std::max)(0.0f, room - out.SummaryX - (w.Id > 0.0f ? w.IdGap : 0.0f));
    out.IdW = (std::min)(w.Id, afterTitle);
    out.SummaryW = (std::min)(w.Summary, afterTitle - out.IdW);
    out.IdX = out.SummaryX + out.SummaryW + w.IdGap;
    return out;
}

} // namespace cmd
} // namespace smatchet

#endif // SMATCHET_COMMANDS_PALETTE_ROWS_PURE_H
