#pragma once

// The two commands of the Assistant's message box, /clear and /model, and the list shown while one is typed. No ImGui.
// Anything else that starts with "/" (a path, say) is an ordinary message.

#include "AiModelCatalog.h"
#include "TextMatchPure.h"

#include <cstddef>
#include <string>
#include <vector>

namespace smatchet {
namespace ai {

enum class AiSlashKind { Clear, Model, UseModel };

struct AiSlashRow {
    AiSlashKind Kind = AiSlashKind::Clear;
    std::string ModelId;   // UseModel: the id, empty for the default model
    std::string ModelName; // UseModel: what the row shows, empty for the default model
};

struct AiSlashList {
    /// The box holds one of the commands, so Enter never sends the text as a message.
    bool IsCommand = false;
    std::vector<AiSlashRow> Rows;
};

/// The rows for `text`, the whole content of the box. `models` is the provider's catalog; when it is empty the
/// provider has none and "/model <name>" takes any name.
inline AiSlashList BuildAiSlashList(const std::string& text, const std::vector<ModelOption>& models) {
    AiSlashList list;
    if (text.empty() || text[0] != '/' || text.find('\n') != std::string::npos) {
        return list;
    }
    const std::string kModelPrefix = "/model ";
    if (text.compare(0, kModelPrefix.size(), kModelPrefix) == 0) {
        list.IsCommand = true;
        const std::size_t from = text.find_first_not_of(' ', kModelPrefix.size());
        const std::string typed =
            from == std::string::npos ? std::string() : text.substr(from, text.find_last_not_of(' ') - from + 1);
        // The words of the filter in any order, as every other picker matches them. No letters-in-order matches: Enter
        // takes the first row, so a near miss must not pick a model.
        const smatchet::textmatch::Query filter = smatchet::textmatch::MakeQuery(typed);
        const auto listed = [&filter](const std::string& name) {
            return smatchet::textmatch::Match(filter, name, smatchet::textmatch::Mode::Substring).Matched();
        };
        AiSlashRow row;
        row.Kind = AiSlashKind::UseModel;
        if (smatchet::textmatch::FindFolded("default", smatchet::textmatch::FoldCopy(typed)) ==
            0) { // a prefix, or empty
            list.Rows.push_back(row);
        }
        const std::string typedFolded = smatchet::textmatch::FoldCopy(typed);
        std::size_t exactAt = list.Rows.size(); // the exact name goes first: Enter must not take a longer one
        for (const ModelOption& m : models) {
            if (listed(m.Id + " " + m.DisplayName)) {
                row.ModelId = m.Id;
                row.ModelName = m.DisplayName;
                const bool exact = smatchet::textmatch::EqualsFolded(m.Id.c_str(), typedFolded) ||
                                   smatchet::textmatch::EqualsFolded(m.DisplayName.c_str(), typedFolded);
                list.Rows.insert(exact ? list.Rows.begin() + static_cast<std::ptrdiff_t>(exactAt++) : list.Rows.end(),
                                 row);
            }
        }
        if (models.empty() && !typed.empty()) {
            row.ModelId = row.ModelName = typed;
            list.Rows.push_back(row);
        }
        return list;
    }
    const std::string typed = text.substr(0, text.find_last_not_of(' ') + 1);
    const struct {
        const char* Name;
        AiSlashKind Kind;
    } kCommands[] = {{"/clear", AiSlashKind::Clear}, {"/model", AiSlashKind::Model}};
    for (const auto& command : kCommands) {
        if (std::string(command.Name).compare(0, typed.size(), typed) == 0) {
            AiSlashRow row;
            row.Kind = command.Kind;
            list.Rows.push_back(row);
        }
    }
    list.IsCommand = !list.Rows.empty();
    return list;
}

/// The selected row after Up or Down; the ends join.
inline int StepAiSlashSelection(int selected, int count, bool down) {
    if (count <= 0) {
        return 0;
    }
    return (selected + (down ? 1 : count - 1)) % count;
}

} // namespace ai
} // namespace smatchet
