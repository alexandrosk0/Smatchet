#pragma once

// ImGui-free helpers for the comment / description template editors in Preferences.

#include "ConfigManager.h" // CommentTemplate

#include <algorithm>
#include <string>
#include <vector>

namespace CommentTemplateListPure {

/// Id for a template added to `templates`: "new_template", or "new_template_2", "new_template_3", ... when taken.
inline std::string NextNewTemplateId(const std::vector<CommentTemplate>& templates) {
    const std::string base = "new_template";
    std::string id = base;
    // At most size() ids are taken, so one of the first size() + 1 candidates is free.
    for (std::size_t n = 2;; ++n) {
        const bool taken =
            std::any_of(templates.begin(), templates.end(), [&id](const CommentTemplate& t) { return t.Id == id; });
        if (!taken) {
            return id;
        }
        id = base + "_" + std::to_string(n);
    }
}

} // namespace CommentTemplateListPure
