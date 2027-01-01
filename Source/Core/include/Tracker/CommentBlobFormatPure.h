#ifndef SMATCHET_COMMENT_BLOB_FORMAT_PURE_H
#define SMATCHET_COMMENT_BLOB_FORMAT_PURE_H

// Comments-cell tooltip blob — the ONE formatter behind fieldValues["comment"].
// Every producer (the Jira search mapper via ParseComments, the lazy hover fetch,
// the comments-modal post-back refresh) converges here so all three tracker
// backends render an identical thread and the text is built once, off the draw
// loop — the grid cell only *references* the stored string per frame.
// The blob is Markdown: the tooltip renders it through the same
// MarkdownPreviewRender path as the description tooltip. The History tooltip
// reuses the entry header + separator via PlainActivityBlobToMarkdown.
// The blob is display text capped at 20 comments; the structured thread (SerializeCommentThread)
// is what the comments modal restores offline, with ParseCommentBlob as the fallback.
// Pure — no I/O, no Logger.h (doctest purity, mirrors GitHubIssueSearchMapping).

#include "ITrackerCollaboration.h"

#include <string>
#include <vector>

namespace smatchet {
namespace tracker {

/// Markdown between two activity entries (comments / history): a thematic break
/// surrounded by blank lines so it can never be read as a setext underline.
constexpr const char* kActivityEntrySeparator = "\n---\n\n";

/// Normalise comment text for the grid tooltip: rewrites UTF-8 bullets
/// (U+2022) to "* ". Everything else passes through byte-for-byte.
std::string CleanCommentOutputAscii(const std::string& input);

/// Backslash-escape every ASCII punctuation character (CommonMark allows escaping any of
/// them) so `text` renders literally as one inline run, and fold CR/LF into spaces so it
/// can never open a new block. For plain text shown through the Markdown renderer.
std::string EscapeMarkdownText(const std::string& text);

/// If `md` ends inside an open fenced code block (``` or ~~~), append the
/// matching closing fence, at the opener's indent, so the block cannot swallow
/// whatever the caller concatenates after it (the next comment in the thread).
/// A backtick run followed by another backtick on its line is inline code, not a
/// fence. Balanced input is returned unchanged.
std::string CloseOpenCodeFence(const std::string& md);

/// A fence line as the preview reads it (md4c without indented code blocks): spaces, as many as there are, then a run
/// of 3 or more '`' or '~'. On a match, reports the indent, the fence character, the run length, and whether only white
/// space follows the run (a closing fence needs that).
bool ParseFenceLine(const std::string& line, std::size_t& outIndent, char& outChar, std::size_t& outLen,
                    bool& outBareRun);

/// The length of the list marker at `pos` ("- ", "1. ") with the blanks after it, or 0.
std::size_t ListMarkerLength(const std::string& line, std::size_t pos);

/// Markdown header line for one activity entry: `**Author** YYYY-MM-DD`. The author is
/// trimmed and only its restyling characters (`\ * _ ` < [ ] ~ &`) are escaped, so a stored
/// blob stays searchable by most names; an empty author becomes "Unknown"; an empty date
/// drops the trailing space.
std::string ActivityEntryHeader(const std::string& author, const std::string& date);

/// Keep a Markdown body's single line breaks as line breaks (GitHub renders comment newlines
/// that way; plain-text fallback bodies rely on it): every non-blank line followed by a
/// non-blank line gets a trailing two-space hard break, except inside or on a fenced code
/// block. CRLF is normalised to LF.
std::string PreserveLineBreaks(const std::string& md);

/// The one display transform for a comment body, shared by the Comments tooltip blob and the
/// comments modal: CommentHtmlToMarkdown when `bodyHasHtml` (TrackerIssueComment::BodyHasHtml), then
/// CleanCommentOutputAscii, CloseOpenCodeFence and PreserveLineBreaks. A fetched comment goes through the overload that
/// takes it whole, so its flag cannot be left out.
std::string CommentBodyDisplayMarkdown(const std::string& body, bool bodyHasHtml);
std::string CommentBodyDisplayMarkdown(const TrackerIssueComment& comment);

/// Render-time view of a plain activity blob (the History field, which ParseChangelog
/// stores as plain "[Author] date" / "field: from -> to" text so the grid cell and the
/// text filter keep reading it verbatim) as Markdown in the Comments-tooltip shape:
/// each "[Author] date" line that starts an entry becomes an ActivityEntryHeader, entries
/// are joined by kActivityEntrySeparator, and every other line is escaped
/// (EscapeMarkdownText) with its line breaks kept. Content is never dropped.
std::string PlainActivityBlobToMarkdown(const std::string& blob);

/// Flatten a comment thread into the Markdown blob the Comments-cell tooltip
/// shows. Per entry:
///   **Author** YYYY-MM-DD
///   (blank line)
///   markdown body
/// entries joined by kActivityEntrySeparator, NEWEST FIRST (sorted by
/// CreatedAtSec descending — callers need not pre-order). Dates render as the UTC
/// calendar day; a non-positive CreatedAtSec renders no date. Bodies pass through
/// CommentBodyDisplayMarkdown; entries with an empty body are
/// skipped. Caps: at most 20 comments and 12000 chars total. The comment that
/// does not fit is cut at a line, or inside a very long one, with an open code
/// block closed, and a note says that it goes on, or that there are more, in
/// the comments window. Only empty/no-usable-input yields an empty string.
/// Never throws.
std::string FormatCommentBlob(const std::vector<TrackerIssueComment>& comments);

/// The structured thread stored under kCommentThreadRichKey (CachedTicketTypes.h), next to the
/// display blob: a JSON array of {id, author, body, created, updated, html}, oldest first (stable by
/// CreatedAtSec). Keeps the newest 50 comments, then drops the oldest until the text is at most
/// 64 KiB; a comment too large to fit on its own is dropped. Invalid UTF-8 is replaced. Returns ""
/// for an empty input, when nothing fits, or on any failure. Never throws.
std::string SerializeCommentThread(const std::vector<TrackerIssueComment>& comments);

/// Inverse of SerializeCommentThread (bounded parse). False on malformed JSON or a non-array, with
/// `out` cleared; entries that are not objects are skipped and missing fields default. Never throws.
bool ParseCommentThread(const std::string& json, std::vector<TrackerIssueComment>& out);

/// Whether the comments tooltip needs the thread fetched: nothing is stored yet, or an older version stored the thread
/// of a GitHub issue without saying that it holds HTML, and `blob` shows the markup. One fetch repairs that. Only for
/// the focused pane, and never while the tracker is offline (Pillar 6).
bool ShouldFetchCommentsForTooltip(bool focused, bool offline, const std::string& backendKey, const std::string& blob,
                                   const std::string& threadJson);

/// Best-effort inverse of FormatCommentBlob, for rows saved before the structured thread existed:
/// entries come back oldest first, the author unescaped, the date as midnight UTC of the stored day
/// (0 when the header has none) and the body with the display line breaks undone. A blob in the
/// older plain "[Author] YYYY-MM-DD" shape parses too. An unrecognised blob yields no entries.
std::vector<TrackerIssueComment> ParseCommentBlob(const std::string& blob);

} // namespace tracker
} // namespace smatchet

#endif // SMATCHET_COMMENT_BLOB_FORMAT_PURE_H
