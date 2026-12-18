#pragma once

/// Which fixed key (Config/FixedShortcuts.h) a rebindable row also triggers, for the shortcut editor's warning
/// (docs/audits/INPUT_UX_AUDIT.md #153). No ImGui frame needed, so it is testable without a UI loop.

#include "Config/FixedShortcuts.h"
#include "ImGuiHotkey.h"
#include "KeybindingsConfig.h"
#include "Ui/DialogKeysPure.h"

#include <cstddef>
#include <string>
#include <vector>

namespace smatchet {
namespace ui {

/// The combos of " / "-separated `keys` that parse; words and sequences are skipped.
inline std::vector<ImGuiBugHotkey> ParseFixedKeys(const char* keys) {
    std::vector<ImGuiBugHotkey> out;
    const std::string all = keys != nullptr ? keys : "";
    std::size_t start = 0;
    while (start < all.size()) {
        std::size_t end = all.find(" / ", start);
        if (end == std::string::npos) {
            end = all.size();
        }
        ImGuiBugHotkey hk;
        if (ParseImGuiHotkey(all.substr(start, end - start), hk)) {
            out.push_back(hk);
        }
        start = end + 3U;
    }
    return out;
}

struct FixedShortcutClash {
    const FixedShortcut* Fixed = nullptr; ///< null: no clash
    std::string Combo;                    ///< the row's combo, as the user spelled it
};

/// The first fixed key one of `row`'s combos also triggers. Not a clash: a disabled row; a combo the row's own
/// built-in default in `defaults` holds (Ctrl+S, F5, Delete and Ctrl+Enter ship that way on purpose, told apart by
/// focus); and a key read only inside a modal dialog, unless the command still runs under one.
inline FixedShortcutClash FindFixedShortcutClash(const Keybinding& row, const KeybindingsConfig& defaults) {
    // Parsed once: the table is constant.
    static const std::vector<std::vector<ImGuiBugHotkey>> kParsed = [] {
        std::vector<std::vector<ImGuiBugHotkey>> parsed;
        const FixedShortcutList list = FixedShortcuts();
        for (std::size_t i = 0; i < list.Count; ++i) {
            const FixedShortcut& f = list.Items[i];
            parsed.push_back(ParseFixedKeys(f.ClashKeys != nullptr ? f.ClashKeys : f.Keys));
        }
        return parsed;
    }();

    FixedShortcutClash clash;
    if (!row.Enabled) {
        return clash;
    }
    const int di = defaults.FindBindingIndex(row.CommandId, row.ArgsJson);
    const bool underModal = dialogkeys::GlobalShortcutAllowedUnderModal(row.CommandId.c_str());
    const FixedShortcutList list = FixedShortcuts();
    for (const std::string& spec : row.Hotkeys) {
        ImGuiBugHotkey hk;
        if (!ParseImGuiHotkey(spec, hk)) {
            continue;
        }
        bool shipped = false;
        if (di >= 0) {
            for (const std::string& def : defaults.Bindings[static_cast<std::size_t>(di)].Hotkeys) {
                ImGuiBugHotkey d;
                shipped = shipped || (ParseImGuiHotkey(def, d) && SameCombo(d, hk));
            }
        }
        if (shipped) {
            continue;
        }
        for (std::size_t i = 0; i < list.Count; ++i) {
            if (list.Items[i].Scope == FixedScope::Dialog && !underModal) {
                continue;
            }
            for (const ImGuiBugHotkey& fixed : kParsed[i]) {
                if (SameCombo(fixed, hk)) {
                    clash.Fixed = &list.Items[i];
                    clash.Combo = spec;
                    return clash;
                }
            }
        }
    }
    return clash;
}

} // namespace ui
} // namespace smatchet
