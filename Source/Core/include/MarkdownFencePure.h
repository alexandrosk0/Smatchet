#ifndef SMATCHET_MARKDOWN_FENCE_PURE_H
#define SMATCHET_MARKDOWN_FENCE_PURE_H

#include <algorithm>
#include <cstddef>
#include <string>

/// The fence line for a Markdown code block: at least three backticks, and longer than every backtick run in `code`,
/// so no line of the code can close the block.
inline std::string MarkdownFenceFor(const std::string& code) {
    std::size_t longest = 0;
    std::size_t run = 0;
    for (const char c : code) {
        run = c == '`' ? run + 1 : 0;
        longest = (std::max)(longest, run);
    }
    return std::string((std::max)(static_cast<std::size_t>(3), longest + 1), '`');
}

#endif // SMATCHET_MARKDOWN_FENCE_PURE_H
