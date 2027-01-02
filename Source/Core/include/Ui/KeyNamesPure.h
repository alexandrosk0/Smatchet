#pragma once

// Texts that name a key in brackets ("Paste (Ctrl+V)"), for a device without a hardware keyboard. Pure, no ImGui.

#include <cstddef>
#include <string>

namespace smatchet {
namespace ui {

/// True when `text` holds, at `at`, the name of a key or a modifier as the English and French texts write them.
inline bool KeyNameAt(const std::string& text, std::size_t at) {
    static const char* const kNames[] = {"Ctrl+",
                                         "Alt+",
                                         "Shift+",
                                         "Maj+",
                                         "Esc",
                                         "Delete",
                                         "Suppr",
                                         "Enter",
                                         "Entr\xC3\xA9"
                                         "e",
                                         "\xC3\x89"
                                         "chap"};
    for (const char* name : kNames) {
        const std::string key(name);
        if (text.compare(at, key.size(), key) != 0) {
            continue;
        }
        // "Esc" is a key, "Escalated" is not. A name that ends in '+' goes on with the key it modifies.
        const std::size_t end = at + key.size();
        if (key.back() == '+' || end >= text.size() || text[end] == ')' || text[end] == ' ' || text[end] == '+') {
            return true;
        }
    }
    return false;
}

/// `text` without the brackets that start with a key name, and without the space before each. Other brackets stay.
/// Only for the app's own texts: a ticket title may hold "(Ctrl+C)" and has to keep it.
inline std::string WithoutKeyNames(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '(' && KeyNameAt(text, i + 1)) {
            const std::size_t close = text.find(')', i);
            if (close != std::string::npos) {
                while (!out.empty() && out.back() == ' ') {
                    out.pop_back();
                }
                i = close + 1;
                continue;
            }
        }
        out.push_back(text[i]);
        ++i;
    }
    return out;
}

/// For a text that ends in the brackets of a key and holds a user's words before them ("Undo <field> on <ticket>
/// (Ctrl+Z)"): only the last brackets go.
inline std::string WithoutLastKeyName(const std::string& text) {
    const std::size_t last = text.rfind('(');
    if (last == std::string::npos || text.back() != ')' || !KeyNameAt(text, last + 1)) {
        return text;
    }
    const std::size_t end = last > 0 && text[last - 1] == ' ' ? last - 1 : last;
    return text.substr(0, end);
}

} // namespace ui
} // namespace smatchet
