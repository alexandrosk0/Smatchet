#pragma once

// Build-time win: json appears here only as a by-value return-type declaration
// (MarkdownToAdf) and a by-const-reference parameter (AdfToMarkdown) — neither
// needs the complete type in the header. MarkdownConvert.cpp includes the full
// <nlohmann/json.hpp> to build/walk the ADF tree.
#include <nlohmann/json_fwd.hpp>

#include <functional>
#include <string>
#include <vector>

/// Markdown <-> Atlassian Document Format (ADF) and Markdown <-> HTML conversion for the
/// rich-text editing pipeline. Backs the long-text modal editor used by Jira description /
/// environment fields (ADF) and Plane description (HTML). See docs/plans/rich-text-editing-v2-remaining.md
/// for the broader v2 design and the supported subset of constructs.
namespace MarkdownConvert {

/// Bitmask passed to md4c (`MD_FLAG_*`). Single source of truth for the rich-text pipeline
/// and the Markdown preview (keeps parser behavior aligned).
unsigned Md4cParserFlags() noexcept;

/// Parse Markdown into Atlassian Document Format JSON.
/// Top-level shape: `{type:"doc", version:1, content:[...]}`.
/// **Markdown → ADF:** paragraph, heading (1-6), bulletList, orderedList, listItem (incl.
/// task checkbox prefix in text), codeBlock, blockquote, rule, hardBreak, table
/// (tableRow / tableHeader / tableCell), inline images as `mediaInline` (external URL).
/// A mention token `[@Name](mention:<id>)` with a valid id becomes an ADF `mention` node (nested marks dropped); with
/// an invalid id it stays plain text. **ADF → Markdown:** mirrors the above; also emits mentions, `inlineCard` (as URL
/// text), `media` / `mediaInline` / `mediaSingle`, and tables as pipe Markdown. Nodes with no Markdown equivalent are
/// listed in `outDroppedNodeTypes` when using `AdfToMarkdown`. Raw HTML in Markdown is not parsed as HTML (md4c
/// `NOHTML`); it becomes plain text.
nlohmann::json MarkdownToAdf(const std::string& md);

/// Walk an ADF document and emit Markdown for the supported subset (mirror of MarkdownToAdf).
/// `outDroppedNodeTypes`, if non-null, receives the `type` of every ADF node that was skipped
/// because it isn't representable in our Markdown subset (caller can show a "raw mode" banner).
/// `emitMentionTokens` (default off, which keeps today's output byte-identical): write each ADF `mention` node as a
/// mention token `[@Display Name](mention:<id>)` instead of plain `@Display Name`, so the text converts back to a real
/// mention (MarkdownToAdf). A node whose id cannot form a token is still written as plain `@Display Name`. Only the
/// long-text editor opts in.
/// `outLostFormatting`, if non-null, receives each kind of formatting that the Markdown leaves out while it keeps the
/// text, once: the `type` of a mark (`underline`, `textColor`, `alignment`, ...), `mergedCells`, `backgroundColor`. It
/// is apart from `outDroppedNodeTypes` because only a caller that writes the Markdown back loses it.
std::string AdfToMarkdown(const nlohmann::json& adf, std::vector<std::string>* outDroppedNodeTypes = nullptr,
                          bool emitMentionTokens = false, std::vector<std::string>* outLostFormatting = nullptr);

/// Parse Markdown into HTML covering the subset Plane's `description_html` is expected to
/// tolerate (verify against live sanitizer): `<p>`, `<h1>`-`<h6>`, `<strong>`, `<em>`,
/// `<code>`, `<pre><code>`, `<ul>`, `<ol>`, `<li>`, `<a>`, `<br>`, `<hr>`, `<blockquote>`,
/// `<s>`, `<table>`, `<thead>`, `<tbody>`, `<tr>`, `<th>`, `<td>`, `<img>`. Output is
/// XHTML-style (self-closed void tags where applicable).
std::string MarkdownToHtml(const std::string& md);

/// Best-effort HTML-subset to Markdown conversion. Targets the tag set Plane emits in
/// `description_html` (and the same set MarkdownToHtml produces).
/// `outFellBack` (if non-null) is set to true when the input contains tags or attributes
/// outside the recognized allowlist — the caller should switch the modal to raw-mode and
/// preserve the original HTML verbatim instead of trusting the lossy conversion.
/// `outLostFormatting` is as for AdfToMarkdown, with the same names. It does not set `outFellBack`.
std::string HtmlSubsetToMarkdown(const std::string& html, bool* outFellBack = nullptr,
                                 std::vector<std::string>* outLostFormatting = nullptr);

/// True when `text` is taken for HTML rather than Markdown where a value can be either (Plane's description): it
/// starts with `<` and has a closing tag, which typed Markdown essentially never does.
bool IsRawHtml(const std::string& text);

/// Text the user edited as HTML, in a form IsRawHtml recognizes: unchanged when it already is, else inside a
/// `<div>`, so leading text or a lone `<br/>` does not get it converted as Markdown. Blank text stays as it is.
std::string AsRawHtml(const std::string& html);

/// For a tracker that takes Markdown and has its own way to write a mention: copies `md`, calling
/// `write(plainName, id, next, out)` for every mention token outside code, to append what stands in its place.
/// `plainName` is `@Display Name` as written, `next` the byte after the token (0 at the end), `out` the text so far.
std::string RewriteMentionTokens(
    const std::string& md,
    const std::function<void(const std::string& plainName, const std::string& id, char next, std::string& out)>& write);

} // namespace MarkdownConvert
