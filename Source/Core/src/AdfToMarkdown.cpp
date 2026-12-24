// ADF -> Markdown (recursive walker) + HTML-subset -> Markdown state machine, split out of the
// MarkdownConvert god file for the god-file-splits decomposition. Behavior-identical body move.
// Shared state plus the engine entry-point declarations live in the MarkdownConvert_Internal header.

#include "MarkdownConvert.h"
#include "MarkdownConvert_Internal.h"

#include "Logger.h"

extern "C" {
#include "md4c.h"
}

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <numeric>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

using nlohmann::json;

namespace MarkdownConvert {
namespace md_detail {

void AppendIndent(std::ostringstream& out, int spaces) {
    for (int i = 0; i < spaces; ++i)
        out << ' ';
}

// Bounds on what remote ticket content can make the converters write. Without them a small hostile
// document grows without limit on the way to Markdown: every list item is indented by its nesting
// depth, and every table row is padded to the widest row.

/// Deepest list indent written, in spaces. Deeper lists keep this indent.
const int kMaxListIndentSpaces = 64;
/// Most HTML elements held open at once; an element opened beyond it is treated as unsupported markup.
const size_t kMaxHtmlOpenElements = 256;
/// Most cells (rows x widest row) a table is padded out to. A larger table is written with each row
/// at its own width, so no cell is lost and the output stays proportional to the input.
const size_t kMaxPaddedTableCells = 16384;

/// `cell` with every '|' escaped as "\|", in one pass.
std::string EscapeTableCellPipes(const std::string& cell) {
    std::string escaped;
    escaped.reserve(cell.size() + 8);
    for (const char ch : cell) {
        if (ch == '|') {
            escaped.push_back('\\');
        }
        escaped.push_back(ch);
    }
    return escaped;
}

/// Writes `rows` as a pipe table: a header separator after the first row, then a blank line. Short
/// rows are padded to the widest one while the table stays within kMaxPaddedTableCells.
void AppendPipeTableRows(std::ostringstream& out, const std::vector<std::vector<std::string>>& rows) {
    const size_t widest =
        std::accumulate(rows.begin(), rows.end(), size_t{},
                        [](size_t acc, const std::vector<std::string>& r) { return (std::max)(acc, r.size()); });
    const bool pad = widest == 0 || rows.size() <= kMaxPaddedTableCells / widest;
    bool firstRow = true;
    for (const auto& r : rows) {
        const size_t ncol = pad ? widest : r.size();
        out << '|';
        for (size_t i = 0; i < ncol; ++i) {
            out << ' ';
            if (i < r.size())
                out << EscapeTableCellPipes(r[i]);
            out << " |";
        }
        out << '\n';
        if (firstRow) {
            out << '|';
            for (size_t i = 0; i < ncol; ++i)
                out << " --- |";
            out << '\n';
            firstRow = false;
        }
    }
    out << '\n';
}

// Per-node-type inline emitters for the ADF→Markdown walk. `EmitInlineText` is a
// thin dispatch that looks up a handler keyed by node `type` and invokes it
// against the shared output stream. Every handler emits exactly the bytes the
// original if-else branch produced — output is byte-for-byte identical (pinned
// by tests/Core/MarkdownConvert.test.cpp / MarkdownConvertAdf.test.cpp).

// A string field of a server-sent ADF object, or "" when the object or the field has another type.
// nlohmann value() throws type_error on a present non-string key, and such a throw escapes AdfToMarkdown
// (it has no catch) and aborts the offline-queue merge.
std::string StringField(const json& obj, const char* key) {
    if (!obj.is_object())
        return std::string();
    const auto it = obj.find(key);
    return (it != obj.end() && it->is_string()) ? it->get<std::string>() : std::string();
}

// The "attrs" object of an ADF node, or an empty object when it is missing or not an object.
const json& AttrsOf(const json& node) {
    static const json kEmpty = json::object();
    if (!node.is_object())
        return kEmpty;
    const auto it = node.find("attrs");
    return (it != node.end() && it->is_object()) ? *it : kEmpty;
}

// The "content" member of an ADF node, or an empty array when the node is not an object or has none.
// The walkers check the member's own type, so a non-array value passes through as it is.
const json& ContentOf(const json& node) {
    static const json kEmpty = json::array();
    if (!node.is_object())
        return kEmpty;
    const auto it = node.find("content");
    return it != node.end() ? *it : kEmpty;
}

// An integer attribute of an ADF node (heading level, list start), or `def` when it is missing or not an
// integer. Clamped to the 9 digits CommonMark allows a list start, which also keeps the counters from overflowing.
int IntAttr(const json& node, const char* key, int def) {
    const json& attrs = AttrsOf(node);
    const auto it = attrs.find(key);
    if (it == attrs.end() || !it->is_number_integer())
        return def;
    constexpr long long kMax = 999999999LL;
    if (it->is_number_unsigned()) // read unsigned first: one above INT64_MAX would wrap negative
        return static_cast<int>((std::min)(it->get<unsigned long long>(), static_cast<unsigned long long>(kMax)));
    const long long v = it->get<long long>();
    return static_cast<int>((std::max)(0LL, (std::min)(v, kMax)));
}

// Collect the emphasis wrappers and link/code state for a text node's `marks`
// array. `isCode` short-circuits other emphasis (inline code wins).
void CollectInlineMarks(const json& node, std::vector<const char*>& openWrap, std::vector<const char*>& closeWrap,
                        std::string& href, bool& isCode) {
    if (!node.contains("marks") || !node["marks"].is_array())
        return;
    for (const auto& m : node["marks"]) {
        const std::string mt = StringField(m, "type");
        if (mt == "strong") {
            openWrap.push_back("**");
            closeWrap.push_back("**");
        } else if (mt == "em") {
            openWrap.push_back("*");
            closeWrap.push_back("*");
        } else if (mt == "strike") {
            openWrap.push_back("~~");
            closeWrap.push_back("~~");
        } else if (mt == "code") {
            isCode = true;
        } else if (mt == "link") {
            href = StringField(AttrsOf(m), "href");
        }
    }
}

// Inline Markdown output for one run of ADF inline nodes. Plain text is held until the next markup (or
// Flush) and then escaped as one run: an entity reference split across adjacent text nodes, or across
// marks that render as nothing (underline, text color), would otherwise re-form in the joined Markdown.
// Markup ends a run safely when it begins with a character that cannot be part of a reference. Markup
// that may not (an emoji short name, a card URL) goes through MarkupString, which escapes the run as it
// reads with that markup after it.
class InlineMdOut {
  public:
    explicit InlineMdOut(std::ostringstream& sink) : md(sink) {}
    void Text(const std::string& plain) { pending += plain; }
    std::ostringstream& Markup() {
        Flush();
        return md;
    }
    void MarkupString(const std::string& markup) {
        if (!pending.empty() && pending.find('&') != std::string::npos) {
            std::string escaped;
            AppendMdTextEscapingEntities(escaped, pending + markup, pending.size());
            md << escaped;
            pending.clear();
        }
        Markup() << markup;
    }
    /// Before markup that starts with `[`: a held `!` right before it would turn the link into an image, so it is
    /// written escaped.
    void EscapeTrailingBang() {
        if (!pending.empty() && pending.back() == '!') {
            pending.pop_back();
            Flush();
            md << "\\!";
        }
    }
    void Flush() {
        if (!pending.empty()) {
            WriteMdTextEscapingEntities(md, pending);
            pending.clear();
        }
    }

  private:
    std::ostringstream& md;
    std::string pending;
};

void EmitInlineTextNode(const json& node, InlineMdOut& o) {
    // nlohmann value() throws type_error when the key exists but is not a string
    // (e.g. a malformed server node with a numeric "text"), which would escape
    // AdfToMarkdown and abort the offline-queue merge. Read it type-safely.
    std::string text =
        (node.contains("text") && node["text"].is_string()) ? node["text"].get<std::string>() : std::string();
    // Apply marks innermost-first when emitting; ADF stores marks innermost-last in its array.
    // Scratch buffers are thread_local + const char* (no std::string heap churn on the hot
    // text-node path); capacity persists across calls within a thread.
    static thread_local std::vector<const char*> openWrap;
    static thread_local std::vector<const char*> closeWrap;
    openWrap.clear();
    closeWrap.clear();
    std::string href;
    bool isCode = false;
    CollectInlineMarks(node, openWrap, closeWrap, href, isCode);
    if (isCode) {
        // Inline code wins: drop other emphasis on this run. md4c decodes no entity inside code.
        o.Markup() << "`" << text << "`";
        return;
    }
    // Autolink shortcut: when the visible text equals the link target, emit a bare URL
    // instead of [url](url). md4c's MD_FLAG_PERMISSIVEAUTOLINKS turns it back into a link
    // on save, so round-trip semantics are preserved with a cleaner editor surface.
    const bool autolink = !href.empty() && text == href && !HasMdEntityReference(text);
    const bool bracketed = !href.empty() && !autolink;
    if (bracketed || !openWrap.empty()) {
        std::ostringstream& md = o.Markup();
        for (const auto& w : openWrap)
            md << w;
        if (bracketed)
            md << "[";
    }
    o.Text(text);
    if (bracketed || !closeWrap.empty()) {
        std::ostringstream& md = o.Markup();
        if (bracketed)
            md << "](" << href << ")";
        for (auto it = closeWrap.rbegin(); it != closeWrap.rend(); ++it)
            md << *it;
    }
}

void EmitInlineHardBreak(const json&, InlineMdOut& o) { o.Markup() << "  \n"; }

void EmitInlineEmoji(const json& node, InlineMdOut& o) {
    std::string name = StringField(AttrsOf(node), "shortName");
    if (name.empty())
        name = StringField(node, "text");
    if (!name.empty())
        o.MarkupString(name);
}

void EmitInlineCard(const json& node, InlineMdOut& o) {
    // Jira smart link / Atlassian inline card. Render as a bare URL — Markdown's permissive
    // autolinks turn it back into a hyperlink on save, so the round-trip preserves the link
    // semantics with the cleanest possible editor surface (one URL, no [text](url) wrapping).
    // The smart-card rendering is lost on save (becomes a regular hyperlink in ADF).
    const std::string url = StringField(AttrsOf(node), "url");
    if (!url.empty()) {
        o.MarkupString(url);
    }
}

bool& EmitMentionTokensFlag() {
    static thread_local bool flag = false;
    return flag;
}

void EmitInlineMention(const json& node, InlineMdOut& o) {
    // ADF @-mention. Use the display text from attrs.text; fall back to id if missing.
    const json& attrs = AttrsOf(node);
    if (attrs.empty())
        return;
    const std::string id = StringField(attrs, "id");
    std::string mtxt = StringField(attrs, "text");
    if (mtxt.empty())
        mtxt = std::string("@") + id;
    // Opt-in (AdfToMarkdown emitMentionTokens): write the mention token back so a save keeps the mention. An id that
    // cannot form a token falls back to today's plain `@Name`, so only that one node is flattened.
    if (EmitMentionTokensFlag() && smatchet::ui::mention::IsValidMentionId(id)) {
        o.EscapeTrailingBang();
        o.Markup() << smatchet::ui::mention::FormatMentionToken(mtxt, id);
        return;
    }
    o.Text(mtxt);
}

void EmitInlineMedia(const json& node, InlineMdOut& o) {
    const json& attrs = AttrsOf(node);
    std::string url = StringField(attrs, "url");
    if (url.empty()) {
        const std::string id = StringField(attrs, "id");
        if (!id.empty())
            url = "attachment:" + id;
    }
    o.Markup() << "![" << EscapeMdImageAlt(StringField(attrs, "alt")) << "](" << url << ")";
}

using InlineEmitter = void (*)(const json&, InlineMdOut&);

const std::unordered_map<std::string, InlineEmitter>& InlineEmitters() {
    static const std::unordered_map<std::string, InlineEmitter> m = {
        {"text", EmitInlineTextNode},   {"hardBreak", EmitInlineHardBreak}, {"emoji", EmitInlineEmoji},
        {"inlineCard", EmitInlineCard}, {"mention", EmitInlineMention},     {"mediaInline", EmitInlineMedia},
        {"media", EmitInlineMedia},
    };
    return m;
}

void EmitInlineText(const json& node, InlineMdOut& o) {
    if (!node.is_object())
        return;
    const std::string type = StringField(node, "type");
    const auto& emitters = InlineEmitters();
    const auto it = emitters.find(type);
    if (it != emitters.end()) {
        it->second(node, o);
        return;
    }
    // Unmapped inline node (status lozenge, inline extension, ...): keep its display text, as the
    // plain-text flattener does, rather than silently dropping the words. A node whose `type` is
    // missing or mistyped but which carries its own string `text` keeps that text too.
    const std::string display = StringField(AttrsOf(node), "text");
    if (!display.empty()) {
        o.Text(display);
        return;
    }
    const std::string own = StringField(node, "text");
    if (!own.empty())
        o.Text(own);
}

static bool MatchStoredTaskPrefix(const json& paraContent, bool* doneOut) {
    if (!paraContent.is_array() || paraContent.empty())
        return false;
    if (StringField(paraContent[0], "type") != "text")
        return false;
    // A malformed node can have the text type but no string text value. Reading it as a
    // string would raise a JSON type error that escapes the ADF-to-Markdown conversion,
    // which has no catch, and aborts the offline-queue merge — so guard first.
    if (!paraContent[0].contains("text") || !paraContent[0]["text"].is_string())
        return false;
    const std::string& t = paraContent[0]["text"].get_ref<const std::string&>();
    if (t.size() >= 4 && t.compare(0, 4, "[ ] ") == 0) {
        *doneOut = false;
        return true;
    }
    if (t.size() >= 4 && t.compare(0, 4, "[x] ") == 0) {
        *doneOut = true;
        return true;
    }
    if (t.size() >= 4 && t.compare(0, 4, "[X] ") == 0) {
        *doneOut = true;
        return true;
    }
    return false;
}

static void EmitParagraphInlineSkipTaskPrefix(const json& paraContent, std::ostringstream& out) {
    if (!paraContent.is_array())
        return;
    constexpr size_t kSkip = 4;
    InlineMdOut o(out);
    bool firstText = true;
    for (const auto& c : paraContent) {
        if (firstText && c.is_object() && StringField(c, "type") == "text") {
            const std::string t = StringField(c, "text");
            if (t.size() > kSkip) {
                json c2 = c;
                c2["text"] = t.substr(kSkip);
                EmitInlineText(c2, o);
            } else if (t.size() < kSkip) {
                EmitInlineText(c, o);
            }
            firstText = false;
            continue;
        }
        EmitInlineText(c, o);
        if (c.is_object() && StringField(c, "type") == "text")
            firstText = false;
    }
    o.Flush();
}

void EmitInlineRun(const json& contentArr, std::ostringstream& out) {
    if (!contentArr.is_array())
        return;
    InlineMdOut o(out);
    for (const auto& child : contentArr) {
        EmitInlineText(child, o);
    }
    o.Flush();
}

// Flatten one inline run to a single line (GFM cells are single-line — collapse any newline).
static std::string MarkdownCellFlattenInline(const json& inlineArr) {
    std::ostringstream o;
    EmitInlineRun(inlineArr, o);
    std::string t = o.str();
    std::replace_if(t.begin(), t.end(), [](char ch) { return ch == '\n' || ch == '\r'; }, ' ');
    return t;
}

// BACKLOG B5: a GFM table cell is single-line and holds no block content, so ADF cell blocks
// must be flattened. The prior version emitted only first-level paragraphs — silently dropping
// lists and running multiple paragraphs together. Instead, collect each block's inline text and
// join blocks with an HTML `<br>` (the GFM-safe in-cell line break), and represent list items
// with a marker, so multiple paragraphs and lists survive the ADF→Markdown conversion instead
// of being merged or dropped. Deeper fidelity (code blocks, nested lists/tables inside a cell)
// remains tracked in RICH_TEXT_EDITING_V2; until then those block types are reported in
// `dropped`, so callers (the editor's save gate, the comment mapper's fallback) see the loss.
static std::string MarkdownCellPlainInner(const json& cell, std::vector<std::string>& dropped) {
    std::vector<std::string> segments;
    if (cell.contains("content") && cell["content"].is_array()) {
        for (const auto& blk : cell["content"]) {
            const std::string bt = StringField(blk, "type");
            if (bt == "paragraph") {
                std::string t = MarkdownCellFlattenInline(ContentOf(blk));
                if (!t.empty())
                    segments.push_back(std::move(t));
            } else if (bt == "bulletList" || bt == "orderedList") {
                const bool ordered = (bt == "orderedList");
                int order = ordered ? IntAttr(blk, "order", 1) : 1;
                if (blk.contains("content") && blk["content"].is_array()) {
                    for (const auto& li : blk["content"]) {
                        if (StringField(li, "type") != "listItem")
                            continue;
                        std::ostringstream lo;
                        if (li.contains("content") && li["content"].is_array()) {
                            for (const auto& lblk : li["content"]) {
                                const std::string lt = StringField(lblk, "type");
                                if (lt == "paragraph")
                                    EmitInlineRun(ContentOf(lblk), lo);
                                else
                                    dropped.push_back(lt.empty() ? std::string("<unknown>") : lt);
                            }
                        }
                        std::string t = lo.str();
                        std::replace_if(t.begin(), t.end(), [](char ch) { return ch == '\n' || ch == '\r'; }, ' ');
                        if (!t.empty())
                            segments.push_back((ordered ? std::to_string(order) + ". " : "- ") + t);
                        if (ordered)
                            ++order;
                    }
                }
            } else {
                // codeBlock, nested table, mediaSingle, ...: not representable in a GFM cell (B5).
                dropped.push_back(bt.empty() ? std::string("<unknown>") : bt);
            }
        }
    }
    std::string joined;
    for (size_t i = 0; i < segments.size(); ++i) {
        if (i != 0)
            joined += "<br>";
        joined += segments[i];
    }
    return joined;
}

static void EmitMarkdownTable(const json& table, AdfWalkState& s) {
    if (!table.contains("content") || !table["content"].is_array())
        return;
    std::vector<std::vector<std::string>> rows;
    for (const auto& row : table["content"]) {
        if (StringField(row, "type") != "tableRow")
            continue;
        std::vector<std::string> cells;
        if (row.contains("content") && row["content"].is_array()) {
            for (const auto& cell : row["content"]) {
                const std::string ct = StringField(cell, "type");
                if (ct == "tableHeader" || ct == "tableCell") {
                    cells.push_back(MarkdownCellPlainInner(cell, s.dropped));
                }
            }
        }
        if (!cells.empty())
            rows.push_back(std::move(cells));
    }
    if (rows.empty())
        return;
    AppendIndent(s.out, s.listIndent);
    AppendPipeTableRows(s.out, rows);
}

void EmitAdfBlock(const json& node, AdfWalkState& s);

void EmitAdfChildren(const json& node, AdfWalkState& s) {
    if (!node.is_object())
        return;
    if (!node.contains("content") || !node["content"].is_array())
        return;
    for (const auto& child : node["content"]) {
        EmitAdfBlock(child, s);
    }
}

// Table-driven ADF-block → Markdown dispatch. `EmitAdfBlock` is a thin lookup
// that, per node `type`, finds a handler in `AdfBlockHandlers()` and invokes it
// against the shared `AdfWalkState`. Unknown types record a dropped-node entry.
// Every handler emits exactly the bytes the original if-else branch produced —
// output is byte-for-byte identical (pinned by the MarkdownConvert tests).

void EmitAdfParagraph(const json& node, AdfWalkState& s) {
    AppendIndent(s.out, s.listIndent);
    if (s.insideBlockquote)
        s.out << "> ";
    EmitInlineRun(ContentOf(node), s.out);
    s.out << "\n\n";
}

void EmitAdfHeading(const json& node, AdfWalkState& s) {
    const int level = IntAttr(node, "level", 1);
    const int clamped = (std::max)(1, (std::min)(6, level));
    for (int i = 0; i < clamped; ++i)
        s.out << '#';
    s.out << ' ';
    EmitInlineRun(ContentOf(node), s.out);
    s.out << "\n\n";
}

void EmitAdfBulletList(const json& node, AdfWalkState& s) {
    s.listMarkerStack.push_back('-');
    s.orderedCounters.push_back(0);
    EmitAdfChildren(node, s);
    s.listMarkerStack.pop_back();
    s.orderedCounters.pop_back();
    if (s.listIndent == 0)
        s.out << "\n";
}

void EmitAdfOrderedList(const json& node, AdfWalkState& s) {
    const int start = IntAttr(node, "order", 1);
    s.listMarkerStack.push_back('1');
    s.orderedCounters.push_back(start - 1);
    EmitAdfChildren(node, s);
    s.listMarkerStack.pop_back();
    s.orderedCounters.pop_back();
    if (s.listIndent == 0)
        s.out << "\n";
}

// Emit the list-item marker ("1. ", "- ", or their task-list variants).
void EmitListItemMarker(AdfWalkState& s, bool taskItem, bool taskDone) {
    const char marker = s.listMarkerStack.empty() ? '-' : s.listMarkerStack.back();
    if (marker == '1') {
        ++s.orderedCounters.back();
        s.out << s.orderedCounters.back();
        if (taskItem) {
            s.out << (taskDone ? ". [x] " : ". [ ] ");
        } else {
            s.out << ". ";
        }
    } else {
        if (taskItem) {
            s.out << (taskDone ? "- [x] " : "- [ ] ");
        } else {
            s.out << "- ";
        }
    }
}

// Render listItem children inline-style: the first paragraph stays on the marker
// line, subsequent blocks indent.
void EmitListItemChildren(const json& node, AdfWalkState& s, bool taskItem) {
    if (!node.contains("content") || !node["content"].is_array()) {
        s.out << "\n";
        return;
    }
    const auto& children = node["content"];
    bool first = true;
    const int prevIndent = s.listIndent;
    for (const auto& c : children) {
        const std::string ct = c.is_object() ? StringField(c, "type") : std::string();
        if (first && ct == "paragraph") {
            if (taskItem) {
                EmitParagraphInlineSkipTaskPrefix(ContentOf(c), s.out);
            } else {
                EmitInlineRun(ContentOf(c), s.out);
            }
            s.out << "\n";
            first = false;
        } else {
            s.listIndent = (std::min)(prevIndent + 2, kMaxListIndentSpaces);
            EmitAdfBlock(c, s);
            s.listIndent = prevIndent;
            first = false;
        }
    }
    if (first) {
        // Empty list item — still need newline.
        s.out << "\n";
    }
}

void EmitAdfListItem(const json& node, AdfWalkState& s) {
    AppendIndent(s.out, s.listIndent);
    bool taskItem = false;
    bool taskDone = false;
    if (node.contains("content") && node["content"].is_array() && !node["content"].empty()) {
        const auto& fc = node["content"][0];
        if (fc.is_object() && StringField(fc, "type") == "paragraph") {
            taskItem = MatchStoredTaskPrefix(ContentOf(fc), &taskDone);
        }
    }
    EmitListItemMarker(s, taskItem, taskDone);
    EmitListItemChildren(node, s, taskItem);
}

void EmitAdfMediaSingle(const json& node, AdfWalkState& s) {
    AppendIndent(s.out, s.listIndent);
    if (node.contains("content") && node["content"].is_array()) {
        for (const auto& ch : node["content"]) {
            if (StringField(ch, "type") == "media") {
                InlineMdOut o(s.out);
                EmitInlineText(ch, o);
                o.Flush();
            }
        }
    }
    s.out << "\n\n";
}

void EmitAdfTable(const json& node, AdfWalkState& s) { EmitMarkdownTable(node, s); }

void EmitAdfCodeBlock(const json& node, AdfWalkState& s) {
    const std::string lang = StringField(AttrsOf(node), "language");
    AppendIndent(s.out, s.listIndent);
    s.out << "```" << lang << "\n";
    // Track the last char emitted for THIS block instead of copying the whole accumulated buffer
    // (s.out.str()) on every code block — the copy made conversion O(blocks × total-output). The
    // opening fence just wrote '\n', so the content is newline-terminated unless a text node ends
    // otherwise; each non-empty text node updates lastCh.
    char lastCh = '\n';
    if (node.contains("content") && node["content"].is_array()) {
        for (const auto& c : node["content"]) {
            if (c.is_object() && StringField(c, "type") == "text") {
                const std::string text = StringField(c, "text");
                if (!text.empty()) {
                    s.out << text;
                    lastCh = text.back();
                }
            }
        }
    }
    if (lastCh != '\n')
        s.out << '\n';
    AppendIndent(s.out, s.listIndent);
    s.out << "```\n\n";
}

void EmitAdfBlockquote(const json& node, AdfWalkState& s) {
    const bool prev = s.insideBlockquote;
    s.insideBlockquote = true;
    EmitAdfChildren(node, s);
    s.insideBlockquote = prev;
}

void EmitAdfRule(const json&, AdfWalkState& s) { s.out << "---\n\n"; }

void EmitAdfHardBreak(const json&, AdfWalkState& s) { s.out << "  \n"; }

void EmitAdfDoc(const json& node, AdfWalkState& s) { EmitAdfChildren(node, s); }

using AdfBlockEmitter = void (*)(const json&, AdfWalkState&);

const std::unordered_map<std::string, AdfBlockEmitter>& AdfBlockHandlers() {
    static const std::unordered_map<std::string, AdfBlockEmitter> m = {
        {"paragraph", EmitAdfParagraph},   {"heading", EmitAdfHeading},
        {"bulletList", EmitAdfBulletList}, {"orderedList", EmitAdfOrderedList},
        {"listItem", EmitAdfListItem},     {"mediaSingle", EmitAdfMediaSingle},
        {"table", EmitAdfTable},           {"codeBlock", EmitAdfCodeBlock},
        {"blockquote", EmitAdfBlockquote}, {"rule", EmitAdfRule},
        {"hardBreak", EmitAdfHardBreak},   {"doc", EmitAdfDoc},
    };
    return m;
}

void EmitAdfBlock(const json& node, AdfWalkState& s) {
    if (!node.is_object()) {
        return;
    }
    // Depth cap: every nested ADF node re-enters here (EmitAdfChildren / list /
    // table / blockquote handlers all funnel back through EmitAdfBlock), so one
    // guard at this chokepoint bounds the whole mutual recursion. A hostile
    // deeply-nested ADF tree (server-supplied) would otherwise overflow the C++
    // stack — Pillar 3. 256 matches json_safe::kDefaultMaxDepth.
    constexpr int kMaxAdfDepth = 256;
    if (s.depth > kMaxAdfDepth) {
        s.dropped.push_back("<depth-capped>");
        return;
    }
    ++s.depth;
    const std::string type = StringField(node, "type");
    const auto& handlers = AdfBlockHandlers();
    const auto it = handlers.find(type);
    if (it != handlers.end()) {
        it->second(node, s);
    } else {
        s.dropped.push_back(type.empty() ? std::string("<unknown>") : type);
    }
    --s.depth;
}

// HTML subset -> Markdown (state machine over a small tag allowlist)

const std::unordered_set<std::string>& HtmlAllowedTags() {
    static const std::unordered_set<std::string> tags = {
        "p",
        "br",
        "hr",
        "h1",
        "h2",
        "h3",
        "h4",
        "h5",
        "h6",
        "strong",
        "b",
        "em",
        "i",
        "s",
        "del",
        "u",
        "code",
        "pre",
        "ul",
        "ol",
        "li",
        "a",
        "blockquote",
        "div",
        "span", // soft-allowed:
                // stripped to
                // plain text
                // wrapping
        "table",
        "thead",
        "tbody",
        "tr",
        "th",
        "td",
        "img",
    };
    return tags;
}

// Decode the character references in HTML text or an attribute value into plain text: every numeric
// reference and every HTML5 named reference ending in ';' (md4c's grammar and table, shared with
// Markdown -> ADF). The caller escapes the result for Markdown, so nothing may stay encoded here.
// `&nbsp;` becomes a plain space so it does not reach the editor as an invisible character. A legacy
// reference without its ';' and an unknown name stay literal, as a browser shows them.
std::string DecodeHtmlEntities(const std::string& s) {
    if (s.find('&') == std::string::npos)
        return s;
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size();) {
        const std::size_t len = s[i] == '&' ? MdEntityReferenceLength(s, i) : 0;
        if (len == 0) {
            out += s[i];
            ++i;
            continue;
        }
        if (s.compare(i, len, "&nbsp;") == 0)
            out += ' ';
        else
            AppendDecodedMdEntity(out, s.data() + i, static_cast<MD_SIZE>(len));
        i += len;
    }
    return out;
}

struct HtmlTagToken {
    std::string name;          // lowercased tag name
    bool isClose = false;      // true for </tag>
    bool isSelfClosed = false; // true for <tag/>
    std::string href;          // populated for <a> opens
    std::string src;           // <img>
    std::string alt;           // <img>
};

// Consume one whitespace-delimited tag-name run (alnum + '-'), lowercased.
// Advances `pos` past the run and returns the collected name.
std::string ConsumeHtmlTagName(const std::string& html, size_t& pos) {
    std::string name;
    while (pos < html.size() && (std::isalnum(static_cast<unsigned char>(html[pos])) || html[pos] == '-')) {
        name += static_cast<char>(std::tolower(static_cast<unsigned char>(html[pos])));
        ++pos;
    }
    return name;
}

// Parse one `name[=value]` attribute starting at `pos`. `pos` must point at a
// non-space, non-'/' attribute-name char. Fills `attrName` (lowercased) and
// `attrValue` (raw, undecoded) and advances `pos` past the attribute.
void ParseOneHtmlAttribute(const std::string& html, size_t& pos, std::string& attrName, std::string& attrValue) {
    while (pos < html.size() && !std::isspace(static_cast<unsigned char>(html[pos])) && html[pos] != '=' &&
           html[pos] != '>' && html[pos] != '/') {
        attrName += static_cast<char>(std::tolower(static_cast<unsigned char>(html[pos])));
        ++pos;
    }
    if (pos < html.size() && html[pos] == '=') {
        ++pos;
        if (pos < html.size() && (html[pos] == '"' || html[pos] == '\'')) {
            const char quote = html[pos++];
            while (pos < html.size() && html[pos] != quote) {
                attrValue += html[pos++];
            }
            if (pos < html.size())
                ++pos;
        } else {
            while (pos < html.size() && !std::isspace(static_cast<unsigned char>(html[pos])) && html[pos] != '>' &&
                   html[pos] != '/') {
                attrValue += html[pos++];
            }
        }
    }
}

// Skip a comment / declaration / processing instruction (`<!...>` or `<?...>`).
// `pos` points just past '<'. Returns true if a (skipped) token was consumed.
bool ParseHtmlBangOrPi(const std::string& html, size_t& pos, HtmlTagToken& outTok) {
    const size_t end = html.find('>', pos);
    if (end == std::string::npos) {
        pos = html.size();
        return false;
    }
    pos = end + 1;
    outTok = HtmlTagToken{};
    outTok.name = "!ignored";
    return true;
}

// Apply one parsed attribute to the token, decoding entities for the subset we
// care about: anchor href, plus image src and alt.
void ApplyHtmlAttribute(const std::string& attrName, const std::string& attrValue, HtmlTagToken& outTok) {
    if (attrName == "href" && outTok.name == "a") {
        outTok.href = DecodeHtmlEntities(attrValue);
    }
    if (attrName == "src" && outTok.name == "img") {
        outTok.src = DecodeHtmlEntities(attrValue);
    }
    if (attrName == "alt" && outTok.name == "img") {
        outTok.alt = DecodeHtmlEntities(attrValue);
    }
}

bool ParseHtmlTag(const std::string& html, size_t& pos, HtmlTagToken& outTok, bool& outFell) {
    // pos points at '<'; returns true if a tag was consumed; advances pos past '>'.
    if (pos >= html.size() || html[pos] != '<')
        return false;
    const size_t start = pos;
    ++pos;
    if (pos >= html.size()) {
        pos = start;
        return false;
    }
    if (html[pos] == '!' || html[pos] == '?') {
        return ParseHtmlBangOrPi(html, pos, outTok);
    }

    if (html[pos] == '/') {
        outTok.isClose = true;
        ++pos;
    }

    std::string name = ConsumeHtmlTagName(html, pos);
    if (name.empty()) {
        pos = start;
        return false;
    }
    outTok.name = name;

    // Parse attributes (only `href` matters for our subset).
    while (pos < html.size() && html[pos] != '>') {
        if (html[pos] == '/') {
            outTok.isSelfClosed = true;
            ++pos;
            continue;
        }
        if (std::isspace(static_cast<unsigned char>(html[pos]))) {
            ++pos;
            continue;
        }
        std::string attrName;
        std::string attrValue;
        ParseOneHtmlAttribute(html, pos, attrName, attrValue);
        ApplyHtmlAttribute(attrName, attrValue, outTok);
        // Other attributes outside our allowlist tip the fallback when the tag itself is allowlisted
        // but the attribute changes meaning (e.g. `class` on <code> is fine; `onclick` on anything
        // else is suspicious). Conservative default: don't trip on unknown attrs to keep Plane's
        // realistic outputs working — only unknown TAGS trip the fallback.
        (void)outFell;
    }
    if (pos < html.size() && html[pos] == '>')
        ++pos;
    return true;
}

// Table-driven HTML→Markdown tag dispatch. `HtmlToMarkdown` is a thin parse
// loop that, per tag, looks up a handler in one of two dispatch tables
// (`HtmlOpenHandlers` / `HtmlCloseHandlers`) keyed by tag name and invokes it
// against a shared `HtmlMdCtx`. Every handler renders exactly the bytes the
// original if-else branch emitted — output is byte-for-byte identical (pinned
// by tests/Core/MarkdownConvert.test.cpp).

// One open element on the parse stack.
struct HtmlMdFrame {
    std::string tag;
    int olCounter = 0; // <ol> running index; reused on <a> frames as a 1-based linkHrefs index.
    int listIndent = 0;
};

// All mutable state the tag handlers share. The former in-function lambdas
// (`tail`, `flushBuffer`, `appendPipeTable`) are now methods so their branches
// live outside the parse loop's body.
struct HtmlMdCtx {
    std::ostringstream out;
    std::string buffer;
    std::vector<std::string*> outPtrStack;
    std::vector<HtmlMdFrame> stack;
    // Href stack for <a> tags. A plain per-call member (never static): a mid-parse exception must
    // not leave stale state that corrupts the next call. Open/close handlers index into it via
    // HtmlMdFrame::olCounter.
    std::vector<std::string> linkHrefs;
    std::vector<std::vector<std::string>> tableRows;
    std::string cellAcc;
    int tableNest = 0;
    bool fellBack = false;
    // Decoded text not yet written to the current sink. It is held until the next markup so a run split
    // by tags that emit nothing (span, u, unknown tags) is escaped as one: an entity reference split
    // across two chunks would otherwise re-form in the joined Markdown. Code and pre text stay verbatim,
    // since md4c reads no entity reference or escape there.
    std::string pendingText;
    bool pendingVerbatim = false;

    HtmlMdCtx() { outPtrStack.push_back(&buffer); }

    void appendText(const std::string& decoded, bool verbatim) {
        if (pendingVerbatim != verbatim)
            flushText();
        pendingText += decoded;
        pendingVerbatim = verbatim;
    }

    void flushText() {
        if (pendingText.empty())
            return;
        std::string& sink = *outPtrStack.back();
        if (pendingVerbatim)
            sink += pendingText;
        else
            AppendMdTextEscapingEntities(sink, pendingText);
        pendingText.clear();
    }

    // The current sink, for markup: pending text is written first.
    std::string& tail() {
        flushText();
        return *outPtrStack.back();
    }

    bool insideCode() const {
        return std::any_of(stack.begin(), stack.end(),
                           [](const HtmlMdFrame& f) { return f.tag == "code" || f.tag == "pre"; });
    }

    void flushBuffer(bool addBlankLine) {
        std::string& tref = tail();
        if (outPtrStack.size() == 1) {
            if (!tref.empty()) {
                out << tref;
                tref.clear();
            }
            if (addBlankLine)
                out << "\n\n";
        } else {
            if (addBlankLine)
                tref += "\n\n";
        }
    }

    void appendPipeTable(const std::vector<std::vector<std::string>>& rows) {
        if (rows.empty())
            return;
        AppendPipeTableRows(out, rows);
    }
};

std::string HtmlInlineOpenMd(const std::string& t) {
    if (t == "strong" || t == "b")
        return "**";
    if (t == "em" || t == "i")
        return "*";
    if (t == "s" || t == "del")
        return "~~";
    if (t == "code")
        return "`";
    // <u>: Markdown has no underline; pass through plain.
    return "";
}

using HtmlTagHandler = void (*)(HtmlMdCtx&, const HtmlTagToken&);

// Open-tag handlers.

void HtmlOpenTable(HtmlMdCtx& c, const HtmlTagToken&) {
    if (c.tableNest > 0) {
        c.fellBack = true;
        return;
    }
    ++c.tableNest;
    c.flushBuffer(true);
    c.tableRows.clear();
    c.stack.push_back({"table", 0, 0});
}

void HtmlOpenTableSection(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.stack.push_back({tok.name, 0, 0}); // thead / tbody
}

void HtmlOpenTr(HtmlMdCtx& c, const HtmlTagToken&) {
    c.tableRows.emplace_back();
    c.stack.push_back({"tr", 0, 0});
}

void HtmlOpenCell(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.flushText();
    c.cellAcc.clear();
    c.outPtrStack.push_back(&c.cellAcc);
    c.stack.push_back({tok.name, 0, 0}); // td / th
}

void HtmlOpenBlock(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.stack.push_back({tok.name, 0, 0}); // p / div
}

void HtmlOpenHeading(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.stack.push_back({tok.name, 0, 0});
    const int level = tok.name[1] - '0';
    for (int i = 0; i < level; ++i)
        c.tail() += '#';
    c.tail() += ' ';
}

void HtmlOpenList(HtmlMdCtx& c, const HtmlTagToken& tok) {
    HtmlMdFrame f{tok.name, 0, 0}; // ul / ol
    if (!c.stack.empty())
        f.listIndent = (std::min)(c.stack.back().listIndent + 2, kMaxListIndentSpaces);
    c.stack.push_back(f);
    c.tail() += "\n";
}

void HtmlOpenLi(HtmlMdCtx& c, const HtmlTagToken&) {
    HtmlMdFrame f{"li", 0, 0};
    if (!c.stack.empty())
        f.listIndent = c.stack.back().listIndent;
    c.stack.push_back(f);
    for (int i = 0; i < f.listIndent; ++i)
        c.tail() += ' ';
    bool ordered = false;
    for (auto it = c.stack.rbegin() + 1; it != c.stack.rend(); ++it) {
        if (it->tag == "ol") {
            ++it->olCounter;
            c.tail() += std::to_string(it->olCounter) + ". ";
            ordered = true;
            break;
        }
        if (it->tag == "ul") {
            c.tail() += "- ";
            break;
        }
    }
    if (!ordered && c.stack.size() == 1)
        c.tail() += "- ";
}

void HtmlOpenBlockquote(HtmlMdCtx& c, const HtmlTagToken&) {
    c.stack.push_back({"blockquote", 0, 0});
    c.tail() += "> ";
}

void HtmlOpenPre(HtmlMdCtx& c, const HtmlTagToken&) {
    c.stack.push_back({"pre", 0, 0});
    c.tail() += "\n```\n";
}

// <u> emits nothing, so it leaves the pending text run open.
void AppendHtmlInlineMark(HtmlMdCtx& c, const std::string& tag) {
    const std::string md = HtmlInlineOpenMd(tag);
    if (!md.empty())
        c.tail() += md;
}

void HtmlOpenInlineMark(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.stack.push_back({tok.name, 0, 0});
    AppendHtmlInlineMark(c, tok.name);
}

void HtmlOpenAnchor(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.stack.push_back({"a", 0, 0});
    c.tail() += "[";
    c.linkHrefs.push_back(tok.href);
    c.stack.back().olCounter = static_cast<int>(c.linkHrefs.size());
}

void HtmlOpenSpan(HtmlMdCtx& c, const HtmlTagToken&) { c.stack.push_back({"span", 0, 0}); }

// Void-tag handlers (br / hr / img).

void HtmlVoidBr(HtmlMdCtx& c, const HtmlTagToken&) { c.tail() += "  \n"; }

void HtmlVoidHr(HtmlMdCtx& c, const HtmlTagToken&) { c.tail() += "\n---\n\n"; }

void HtmlVoidImg(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.tail() += "![" + EscapeMdImageAlt(tok.alt) + "](" + tok.src + ")";
}

// Close-tag handlers: pop the matching open frame off the stack (shared
// `HtmlCloseGenericPop`), then emit the per-tag suffix. The td/th and table
// close paths run extra table-accumulation logic before the generic pop.

// Pops back to and including the nearest frame whose tag == t. Returns the
// popped <a> frame's href (empty otherwise) so the anchor handler can close
// the `](href)` syntax.
std::string HtmlCloseGenericPop(HtmlMdCtx& c, const std::string& t) {
    std::string poppedLinkHref;
    const auto itClose =
        std::find_if(c.stack.rbegin(), c.stack.rend(), [&](const HtmlMdFrame& fr) { return fr.tag == t; });
    if (itClose != c.stack.rend()) {
        auto it = itClose;
        if (t == "a" && it->olCounter > 0) {
            const size_t idx = static_cast<size_t>(it->olCounter) - 1;
            if (idx < c.linkHrefs.size()) {
                poppedLinkHref = c.linkHrefs[idx];
            }
            if (idx + 1 == c.linkHrefs.size())
                c.linkHrefs.pop_back();
        }
        const size_t targetIdx = std::distance(it, c.stack.rend()) - 1;
        while (c.stack.size() > targetIdx + 1)
            c.stack.pop_back();
        c.stack.pop_back();
    }
    return poppedLinkHref;
}

void HtmlCloseCell(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.flushText();
    if (c.outPtrStack.size() > 1 && c.outPtrStack.back() == &c.cellAcc) {
        std::string finished = std::move(c.cellAcc);
        c.cellAcc.clear();
        c.outPtrStack.pop_back();
        if (!c.tableRows.empty()) {
            c.tableRows.back().push_back(std::move(finished));
        }
    }
    HtmlCloseGenericPop(c, tok.name); // td / th
}

void HtmlCloseTable(HtmlMdCtx& c, const HtmlTagToken&) {
    c.appendPipeTable(c.tableRows);
    c.tableRows.clear();
    if (c.tableNest > 0)
        --c.tableNest;
    HtmlCloseGenericPop(c, "table");
}

void HtmlCloseBlock(HtmlMdCtx& c, const HtmlTagToken& tok) {
    HtmlCloseGenericPop(c, tok.name); // p / div / h1-h6 / blockquote all emit "\n\n"
    c.tail() += "\n\n";
}

void HtmlCloseLi(HtmlMdCtx& c, const HtmlTagToken&) {
    HtmlCloseGenericPop(c, "li");
    c.tail() += "\n";
}

void HtmlCloseList(HtmlMdCtx& c, const HtmlTagToken& tok) {
    HtmlCloseGenericPop(c, tok.name); // ul / ol
    c.flushBuffer(true);
}

void HtmlClosePre(HtmlMdCtx& c, const HtmlTagToken&) {
    HtmlCloseGenericPop(c, "pre");
    c.tail() += "\n```\n\n";
}

void HtmlCloseInlineMark(HtmlMdCtx& c, const HtmlTagToken& tok) {
    HtmlCloseGenericPop(c, tok.name);
    AppendHtmlInlineMark(c, tok.name);
}

void HtmlCloseAnchor(HtmlMdCtx& c, const HtmlTagToken&) {
    const std::string href = HtmlCloseGenericPop(c, "a");
    c.tail() += "](";
    c.tail() += href;
    c.tail() += ")";
}

// Pop-only close (thead / tbody / tr / span) — no suffix emitted.
void HtmlClosePopOnly(HtmlMdCtx& c, const HtmlTagToken& tok) { HtmlCloseGenericPop(c, tok.name); }

// Dispatch tables: tag name → handler.

const std::unordered_map<std::string, HtmlTagHandler>& HtmlOpenHandlers() {
    static const std::unordered_map<std::string, HtmlTagHandler> m = {
        {"table", HtmlOpenTable},
        {"thead", HtmlOpenTableSection},
        {"tbody", HtmlOpenTableSection},
        {"tr", HtmlOpenTr},
        {"td", HtmlOpenCell},
        {"th", HtmlOpenCell},
        {"p", HtmlOpenBlock},
        {"div", HtmlOpenBlock},
        {"h1", HtmlOpenHeading},
        {"h2", HtmlOpenHeading},
        {"h3", HtmlOpenHeading},
        {"h4", HtmlOpenHeading},
        {"h5", HtmlOpenHeading},
        {"h6", HtmlOpenHeading},
        {"ul", HtmlOpenList},
        {"ol", HtmlOpenList},
        {"li", HtmlOpenLi},
        {"blockquote", HtmlOpenBlockquote},
        {"pre", HtmlOpenPre},
        {"strong", HtmlOpenInlineMark},
        {"b", HtmlOpenInlineMark},
        {"em", HtmlOpenInlineMark},
        {"i", HtmlOpenInlineMark},
        {"s", HtmlOpenInlineMark},
        {"del", HtmlOpenInlineMark},
        {"u", HtmlOpenInlineMark},
        {"code", HtmlOpenInlineMark},
        {"a", HtmlOpenAnchor},
        {"span", HtmlOpenSpan},
        {"br", HtmlVoidBr},
        {"hr", HtmlVoidHr},
        {"img", HtmlVoidImg},
    };
    return m;
}

const std::unordered_map<std::string, HtmlTagHandler>& HtmlCloseHandlers() {
    static const std::unordered_map<std::string, HtmlTagHandler> m = {
        {"td", HtmlCloseCell},        {"th", HtmlCloseCell},           {"table", HtmlCloseTable},
        {"p", HtmlCloseBlock},        {"div", HtmlCloseBlock},         {"h1", HtmlCloseBlock},
        {"h2", HtmlCloseBlock},       {"h3", HtmlCloseBlock},          {"h4", HtmlCloseBlock},
        {"h5", HtmlCloseBlock},       {"h6", HtmlCloseBlock},          {"blockquote", HtmlCloseBlock},
        {"li", HtmlCloseLi},          {"ul", HtmlCloseList},           {"ol", HtmlCloseList},
        {"pre", HtmlClosePre},        {"strong", HtmlCloseInlineMark}, {"b", HtmlCloseInlineMark},
        {"em", HtmlCloseInlineMark},  {"i", HtmlCloseInlineMark},      {"s", HtmlCloseInlineMark},
        {"del", HtmlCloseInlineMark}, {"u", HtmlCloseInlineMark},      {"code", HtmlCloseInlineMark},
        {"a", HtmlCloseAnchor},       {"thead", HtmlClosePopOnly},     {"tbody", HtmlClosePopOnly},
        {"tr", HtmlClosePopOnly},     {"span", HtmlClosePopOnly},
    };
    return m;
}

// Collapse runs of 3+ newlines down to 2 (paragraph break).
std::string HtmlCollapseNewlines(const std::string& result) {
    std::string collapsed;
    collapsed.reserve(result.size());
    int newlineRun = 0;
    for (char ch : result) {
        if (ch == '\n') {
            ++newlineRun;
            if (newlineRun <= 2)
                collapsed += ch;
        } else {
            newlineRun = 0;
            collapsed += ch;
        }
    }
    return collapsed;
}

std::string HtmlToMarkdown(const std::string& html, bool* outFellBack) {
    HtmlMdCtx c;
    const auto& allowed = HtmlAllowedTags();
    const auto& openHandlers = HtmlOpenHandlers();
    const auto& closeHandlers = HtmlCloseHandlers();

    size_t pos = 0;
    while (pos < html.size()) {
        if (html[pos] != '<') {
            const size_t lt = html.find('<', pos);
            const size_t end = (lt == std::string::npos) ? html.size() : lt;
            c.appendText(DecodeHtmlEntities(html.substr(pos, end - pos)), c.insideCode());
            pos = end;
            continue;
        }

        HtmlTagToken tok;
        const size_t before = pos;
        if (!ParseHtmlTag(html, pos, tok, c.fellBack)) {
            c.tail() += html[before];
            pos = before + 1;
            continue;
        }
        if (tok.name == "!ignored")
            continue;

        // Unknown tag → trip the fallback flag and suppress markup (text inside still emits).
        if (allowed.find(tok.name) == allowed.end()) {
            c.fellBack = true;
            continue;
        }

        if (tok.isClose) {
            const auto it = closeHandlers.find(tok.name);
            if (it != closeHandlers.end())
                it->second(c, tok);
            continue;
        }

        // Nesting no real ticket has: stop opening elements (their text still comes through) and let
        // the caller fall back, so the open-element stack and everything that scans it stay small.
        if (c.stack.size() >= kMaxHtmlOpenElements) {
            c.fellBack = true;
            continue;
        }
        const auto it = openHandlers.find(tok.name);
        if (it != openHandlers.end())
            it->second(c, tok);
    }

    // Malformed HTML (e.g. unclosed <td>) can leave a nested text sink active — merge back and
    // flag fallback so callers can prefer raw-mode. Pending text belongs to the innermost sink.
    c.flushText();
    while (c.outPtrStack.size() > 1) {
        c.fellBack = true;
        std::string orphan = std::move(*c.outPtrStack.back());
        c.outPtrStack.pop_back();
        c.tail() += orphan;
    }
    // If the document ended mid-table (missing </table>), appendPipeTable never fired on the
    // </table> close path and the accumulated rows would be lost. Flush them here so the
    // partial table at least renders as best-effort pipe-table output before the fallback flag
    // routes the caller to raw mode.
    if (!c.tableRows.empty()) {
        c.fellBack = true;
        c.appendPipeTable(c.tableRows);
        c.tableRows.clear();
    }

    c.flushBuffer(false);
    if (outFellBack)
        *outFellBack = c.fellBack;
    return HtmlCollapseNewlines(c.out.str());
}

} // namespace md_detail
} // namespace MarkdownConvert
