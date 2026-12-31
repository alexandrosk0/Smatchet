#ifndef SMATCHET_COMMENT_HTML_PURE_H
#define SMATCHET_COMMENT_HTML_PURE_H

#include <string>

namespace smatchet {
namespace tracker {

/// Rewrites the HTML in a GitHub comment as the Markdown our preview can draw. The preview never interprets HTML, so
/// without this a reader sees the markup, and what is left here stays inert text.
///  - `<!-- ... -->` is removed; one that starts a line and is never closed hides the rest, as on GitHub.
///  - Tags GitHub renders are dropped and their text is kept: `<br>` is a line break, a heading a Markdown heading,
///    a list item a bullet, a block tag (details, p, div, ...) a paragraph break, and an image its alt text.
///  - `[!NOTE]` and the other alert markers of a quote become a bold label.
/// Unknown tags (`vector<int>`), escaped ones, code spans and fenced code are not touched. Linear in the input; pure.
std::string CommentHtmlToMarkdown(const std::string& body);

} // namespace tracker
} // namespace smatchet

#endif // SMATCHET_COMMENT_HTML_PURE_H
