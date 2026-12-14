#pragma once

// Description templates: which templates a draft is offered, and how applying one changes the description text.
// Header-only and pure (no ImGui, no config I/O), so the rules are unit-tested on their own.
// Plan: input-ux-w3-description-templates, slice S3.

#include "StringUtil.h"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace ui {
namespace description_template {

/// Indexes of the templates offered for `projectKey`, project-scoped ones first, each group in list order. A
/// template with an empty `ProjectKey` is offered everywhere; a scoped one only when its key matches
/// (case-insensitive). `T` is any record with a `std::string ProjectKey` (CommentTemplate in the app).
template <typename T>
std::vector<std::size_t> TemplatesForProject(const std::vector<T>& templates, const std::string& projectKey) {
    std::vector<std::size_t> scoped;
    std::vector<std::size_t> everywhere;
    for (std::size_t i = 0; i < templates.size(); ++i) {
        const std::string& key = templates[i].ProjectKey;
        if (key.empty()) {
            everywhere.push_back(i);
        } else if (!projectKey.empty() && EqualsIgnoreCaseAscii(key, projectKey)) {
            scoped.push_back(i);
        }
    }
    scoped.insert(scoped.end(), everywhere.begin(), everywhere.end());
    return scoped;
}

enum class ApplyOutcome {
    Replaced, ///< the box was empty or still held the last applied template: the template replaced it
    Appended, ///< the box held other text: the template went after it, one blank line apart
    TooLong,  ///< the result would not fit the buffer: nothing changes
};

/// What applying `templateText` makes of the description `current`. `lastApplied` is the text of the template this
/// box last applied (empty when none). A box of only whitespace counts as empty. `bufSize` is the fixed buffer's size
/// in bytes, NUL included. On Replaced / Appended the new text is written to `out`; on TooLong `out` is left as is.
/// Typed text is never destroyed.
inline ApplyOutcome ApplyTemplate(const std::string& current, const std::string& lastApplied,
                                  const std::string& templateText, std::size_t bufSize, std::string& out) {
    std::string result;
    ApplyOutcome outcome = ApplyOutcome::Replaced;
    // A box holding only blank lines counts as empty: the template replaces them, not lands after them.
    if (TrimCopyAsciiWhitespace(current).empty() || (!lastApplied.empty() && current == lastApplied)) {
        result = templateText;
    } else {
        std::size_t end = current.size();
        while (end > 0 && (current[end - 1] == '\n' || current[end - 1] == '\r')) {
            --end;
        }
        result.reserve(end + 2 + templateText.size());
        result.assign(current, 0, end);
        result += "\n\n";
        result += templateText;
        outcome = ApplyOutcome::Appended;
    }
    if (result.size() + 1 > bufSize) {
        return ApplyOutcome::TooLong;
    }
    out = std::move(result);
    return outcome;
}

} // namespace description_template
} // namespace ui
} // namespace smatchet
