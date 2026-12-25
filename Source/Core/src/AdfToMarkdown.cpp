// ADF -> Markdown (recursive walker) + HTML-subset -> Markdown state machine, split out of the
// MarkdownConvert god file for the god-file-splits decomposition. Behavior-identical body move.
// Shared state plus the engine entry-point declarations live in the MarkdownConvert_Internal header.

#include "MarkdownConvert.h"
#include "MarkdownConvert_Internal.h"
#include "MarkdownFencePure.h"

#include "Logger.h"
#include "StringUtil.h"

extern "C" {
#include "md4c.h"
}

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <iterator>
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

// Turns "\r\n" and a lone '\r' into '\n'. Markdown ends a line at each of them, so text that goes behind a prefix or a
// fence line by line must not keep a '\r': what follows it would leave the block.
static std::string WithNewlinesOnly(std::string text) {
    std::size_t out = text.find('\r');
    if (out == std::string::npos)
        return text;
    for (std::size_t in = out; in < text.size(); ++in) {
        const bool cr = text[in] == '\r';
        text[out++] = cr ? '\n' : text[in];
        if (cr && in + 1 < text.size() && text[in + 1] == '\n')
            ++in;
    }
    text.resize(out);
    return text;
}

// Append a fenced code block with every non-empty line behind `prefix`, the indent or quote marker of the block
// it sits in: a line without it would end that block and the fence with it.
static void AppendFencedCode(std::string& out, const std::string& code, const std::string& lang,
                             const std::string& prefix) {
    const std::string fence = MarkdownFenceFor(code);
    out += prefix;
    out += fence;
    // An info string with a backtick or a line break would not open a fence.
    if (lang.find_first_of("`\r\n") == std::string::npos)
        out += lang;
    out += '\n';
    // A blank line in a quote needs the '>' too.
    const std::string blankPrefix = prefix.substr(0, prefix.find_last_not_of(' ') + 1);
    std::size_t start = 0;
    while (start < code.size()) {
        const std::size_t newline = code.find('\n', start);
        const std::size_t end = newline == std::string::npos ? code.size() : newline;
        out += end > start ? prefix : blankPrefix;
        out.append(code, start, end - start);
        out += '\n';
        start = end + 1;
    }
    out += prefix;
    out += fence;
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

// Inline Markdown output for one run of ADF inline nodes. Plain text is held until the next markup (or
// Flush) and then escaped as one run: an entity reference split across adjacent text nodes, or across
// marks that render as nothing (underline, text color), would otherwise re-form in the joined Markdown.
// Markup ends a run safely when it begins with a character that cannot be part of a reference. Markup
// that may not (an emoji short name, a card URL) goes through MarkupString, which escapes the run as it
// reads with that markup after it. In a table cell (Place::CellBlock at the start of a block, Place::CellItem
// after a marker the caller wrote) the text is also escaped as EscapeMdCellText describes.
class InlineMdOut {
  public:
    enum class Place : unsigned char { Block, CellBlock, CellItem };

    InlineMdOut(std::ostringstream& sink, std::vector<std::string>& lost, Place where = Place::Block)
        : md(sink), lostFormatting(lost), place(where), atStart(where == Place::CellBlock) {}
    bool InCell() const { return place != Place::Block; }
    void ReportLost(const std::string& formatting) { AddUniqueName(lostFormatting, formatting); }
    void Text(const std::string& plain) { pending += plain; }
    std::ostringstream& Markup() {
        if (!InCell())
            DoubleTrailingBackslashes(pending); // EscapeMdCellText does it for a cell
        Flush();
        atStart = false;
        return md;
    }
    void MarkupString(const std::string& markup) {
        if (!InCell())
            DoubleTrailingBackslashes(pending);
        if (!pending.empty() && pending.find('&') != std::string::npos) {
            std::string escaped;
            AppendMdTextEscapingEntities(escaped, pending + markup, pending.size());
            WriteEscaped(escaped);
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
            if (InCell()) {
                std::string escaped;
                AppendMdTextEscapingEntities(escaped, pending);
                WriteEscaped(escaped);
            } else {
                WriteMdTextEscapingEntities(md, pending);
            }
            pending.clear();
        }
    }

  private:
    void WriteEscaped(const std::string& text) {
        md << (InCell() ? EscapeMdCellText(text, atStart) : text);
        atStart = false;
    }

    std::ostringstream& md;
    std::vector<std::string>& lostFormatting;
    std::string pending;
    Place place;
    bool atStart; ///< nothing written yet in a cell block, so a list marker in the text must be escaped
};

// Collect the emphasis wrappers and link/code state for a text node's `marks`
// array. `isCode` short-circuits other emphasis (inline code wins). Marks that Markdown cannot hold are
// reported in the walk's lost formatting.
void CollectInlineMarks(const json& node, std::vector<const char*>& openWrap, std::vector<const char*>& closeWrap,
                        std::string& href, bool& isCode, InlineMdOut& o) {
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
        } else {
            o.ReportLost(mt.empty() ? std::string("<unknown>") : mt); // underline, textColor, subsup, ...
        }
    }
    if (isCode) {
        // The code span is written without them.
        if (!openWrap.empty())
            o.ReportLost("formatting inside code");
        if (!href.empty())
            o.ReportLost("link inside code");
    }
}

void EmitInlineTextNode(const json& node, InlineMdOut& o) {
    // nlohmann value() throws type_error when the key exists but is not a string
    // (e.g. a malformed server node with a numeric "text"), which would escape
    // AdfToMarkdown and abort the offline-queue merge. Read it type-safely.
    std::string text = WithNewlinesOnly(StringField(node, "text"));
    // Apply marks innermost-first when emitting; ADF stores marks innermost-last in its array.
    // Scratch buffers are thread_local + const char* (no std::string heap churn on the hot
    // text-node path); capacity persists across calls within a thread.
    static thread_local std::vector<const char*> openWrap;
    static thread_local std::vector<const char*> closeWrap;
    openWrap.clear();
    closeWrap.clear();
    std::string href;
    bool isCode = false;
    CollectInlineMarks(node, openWrap, closeWrap, href, isCode, o);
    if (isCode) {
        // Inline code wins: drop other emphasis on this run. md4c decodes no entity inside code.
        o.Markup() << "`" << text << "`";
        return;
    }
    // Autolink shortcut: when the visible text equals the link target, emit a bare URL
    // instead of [url](url). md4c's MD_FLAG_PERMISSIVEAUTOLINKS turns it back into a link
    // on save, so round-trip semantics are preserved with a cleaner editor surface. Not in a table cell: a `<br>`
    // right before or after a bare URL keeps md4c from seeing the link.
    const bool autolink = !o.InCell() && !href.empty() && text == href && !HasMdEntityReference(text);
    const bool bracketed = !href.empty() && !autolink;
    if (bracketed && openWrap.empty())
        o.EscapeTrailingBang();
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

void EmitInlineHardBreak(const json&, InlineMdOut& o) { o.Markup() << (o.InCell() ? kMdCellLineBreak : "  \n"); }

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
        if (o.InCell())
            o.EscapeTrailingBang();
        o.MarkupString(o.InCell() ? "[" + url + "](" + url + ")" : url); // see EmitInlineTextNode on bare URLs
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
    if (!type.empty())
        o.ReportLost(type); // a date or a status comes back as plain text, or not at all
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

static void EmitParagraphInlineSkipTaskPrefix(const json& paraContent, AdfWalkState& s) {
    if (!paraContent.is_array())
        return;
    constexpr size_t kSkip = 4;
    InlineMdOut o(s.out, s.lostFormatting);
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

void EmitInlineRun(const json& contentArr, std::ostringstream& out, std::vector<std::string>& lostFormatting,
                   InlineMdOut::Place place = InlineMdOut::Place::Block) {
    if (!contentArr.is_array())
        return;
    InlineMdOut o(out, lostFormatting, place);
    for (const auto& child : contentArr) {
        EmitInlineText(child, o);
    }
    o.Flush();
}

// Report the marks of a block node (alignment, indentation, breakout), which Markdown has no form for.
static void ReportBlockMarks(const json& block, AdfWalkState& s) {
    const auto marks = block.find("marks");
    if (marks == block.end() || !marks->is_array())
        return;
    for (const json& mark : *marks) {
        const std::string type = StringField(mark, "type");
        AddUniqueName(s.lostFormatting, type.empty() ? std::string("<unknown>") : type);
    }
}

// One inline run on a single line, for a table cell. A line break in the source text becomes a space; a hardBreak
// node is written as kMdCellLineBreak.
static std::string MarkdownCellInline(const json& inlineArr, AdfWalkState& s, InlineMdOut::Place place) {
    std::ostringstream o;
    EmitInlineRun(inlineArr, o, s.lostFormatting, place);
    std::string t = o.str();
    std::replace_if(t.begin(), t.end(), [](char ch) { return ch == '\n' || ch == '\r'; }, ' ');
    return t;
}

// The items of a list in a table cell, one block of the cell each. A second paragraph of an item is a line break in
// it; an empty item and a nested block have no form here and are reported.
static void AppendCellListItems(const json& list, bool ordered, AdfWalkState& s, std::vector<std::string>& blocks) {
    int order = ordered ? IntAttr(list, "order", 1) : 1;
    const json& items = ContentOf(list);
    if (!items.is_array())
        return;
    for (const json& item : items) {
        if (StringField(item, "type") != "listItem")
            continue;
        std::string text;
        const json& children = ContentOf(item);
        if (children.is_array()) {
            for (const json& child : children) {
                const std::string type = StringField(child, "type");
                if (type != "paragraph") {
                    s.dropped.push_back(type.empty() ? std::string("<unknown>") : type);
                    continue;
                }
                ReportBlockMarks(child, s);
                const std::string line = MarkdownCellInline(ContentOf(child), s, InlineMdOut::Place::CellItem);
                if (!text.empty() && !line.empty())
                    text += kMdCellLineBreak;
                text += line;
            }
        }
        if (text.find_first_not_of(' ') == std::string::npos)
            AddUniqueName(s.lostFormatting, "empty list item");
        else
            blocks.push_back((ordered ? std::to_string(order) + ". " : std::string("- ")) + text);
        if (order < 999999999)
            ++order;
    }
}

// A GFM table cell is one line of inline text, so the blocks of an ADF cell are written in the cell form that
// MarkdownToAdf and MarkdownToHtml read back (MarkdownConvert_Internal.h, "Table cells"). Blocks with no such form
// (code blocks, nested tables, media, lists inside a list item) are reported in `dropped`, so callers (the editor's
// save gate, the comment mapper's fallback) see the loss.
static std::string MarkdownCellBlocks(const json& cell, AdfWalkState& s) {
    std::vector<std::string> blocks;
    const json& attrs = AttrsOf(cell);
    if (IntAttr(cell, "colspan", 1) > 1 || IntAttr(cell, "rowspan", 1) > 1)
        AddUniqueName(s.lostFormatting, "merged table cells");
    if (!StringField(attrs, "background").empty())
        AddUniqueName(s.lostFormatting, "table cell background");
    const json& content = ContentOf(cell);
    if (content.is_array()) {
        for (const json& block : content) {
            const std::string type = StringField(block, "type");
            if (type == "paragraph") {
                ReportBlockMarks(block, s);
                blocks.push_back(MarkdownCellInline(ContentOf(block), s, InlineMdOut::Place::CellBlock));
            } else if (type == "bulletList" || type == "orderedList") {
                AppendCellListItems(block, type == "orderedList", s, blocks);
            } else {
                s.dropped.push_back(type.empty() ? std::string("<unknown>") : type);
            }
        }
    }
    std::string joined;
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        if (i != 0)
            joined += kMdCellBlockBreak;
        joined += blocks[i];
    }
    return joined;
}

static void EmitMarkdownTable(const json& table, AdfWalkState& s) {
    if (!table.contains("content") || !table["content"].is_array())
        return;
    if (AttrsOf(table).value("isNumberColumnEnabled", json()) == true)
        AddUniqueName(s.lostFormatting, "numbered table rows");
    std::vector<std::vector<std::string>> rows;
    for (const auto& row : table["content"]) {
        if (StringField(row, "type") != "tableRow")
            continue;
        std::vector<std::string> cells;
        if (row.contains("content") && row["content"].is_array()) {
            for (const auto& cell : row["content"]) {
                const std::string ct = StringField(cell, "type");
                if (ct == "tableHeader" || ct == "tableCell") {
                    // Markdown has exactly one header row, the first.
                    if ((ct == "tableHeader") != rows.empty())
                        AddUniqueName(s.lostFormatting, "table header layout");
                    cells.push_back(MarkdownCellBlocks(cell, s));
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
    ReportBlockMarks(node, s);
    AppendIndent(s.out, s.listIndent);
    EmitInlineRun(ContentOf(node), s.out, s.lostFormatting);
    s.out << "\n\n";
}

void EmitAdfHeading(const json& node, AdfWalkState& s) {
    ReportBlockMarks(node, s);
    const int level = IntAttr(node, "level", 1);
    const int clamped = (std::max)(1, (std::min)(6, level));
    AppendIndent(s.out, s.listIndent);
    for (int i = 0; i < clamped; ++i)
        s.out << '#';
    s.out << ' ';
    EmitInlineRun(ContentOf(node), s.out, s.lostFormatting);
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

bool IsEmptyParagraph(const json& block) {
    if (!block.is_object() || StringField(block, "type") != "paragraph")
        return false;
    const json& content = ContentOf(block);
    return !content.is_array() || content.empty();
}

// True for a block Markdown would read as more text of a paragraph on the line above, so a blank line must come first.
bool JoinsParagraphAbove(const json& block) {
    const std::string type = block.is_object() ? StringField(block, "type") : std::string();
    if (type == "orderedList")
        return IntAttr(block, "order", 1) != 1; // only a list that starts at 1 may interrupt a paragraph
    return type != "bulletList" && type != "codeBlock" && type != "blockquote" && type != "heading";
}

// The first block of an item that is not a paragraph, written on the marker's line without its own indent.
void EmitBlockAfterMarker(const json& block, AdfWalkState& s) {
    std::ostringstream outer;
    outer.swap(s.out);
    EmitAdfBlock(block, s);
    outer.swap(s.out);
    const std::string text = outer.str();
    const std::size_t indent = static_cast<std::size_t>(s.listIndent);
    const bool indented = text.size() >= indent && text.find_first_not_of(' ') >= indent;
    s.out << (indented ? text.substr(indent) : text);
}

// Emits the children of a list item: the first block continues on the marker's line; the others are block emissions
// at the item's own indent.
void EmitListItemChildren(const json& node, AdfWalkState& s, bool taskItem) {
    if (!node.contains("content") || !node["content"].is_array()) {
        s.out << "\n";
        return;
    }
    const auto& children = node["content"];
    // An empty first paragraph before other blocks has nothing to write, and a marker alone on its line would end the
    // item there.
    std::size_t index = 0;
    while (index + 1 < children.size() && IsEmptyParagraph(children[index]))
        ++index;
    if (index >= children.size()) {
        s.out << "\n"; // an item without content still ends its line
        return;
    }
    const int prevIndent = s.listIndent;
    // A further block of the item starts at the column of its text: after "- ", or after "1. ", which is wider.
    const bool ordered = !s.listMarkerStack.empty() && s.listMarkerStack.back() == '1';
    const int markerWidth = ordered ? static_cast<int>(std::to_string(s.orderedCounters.back()).size()) + 2 : 2;
    if (prevIndent + markerWidth > kMaxListIndentSpaces)
        AddUniqueName(s.dropped, "<depth-capped>");
    const int itemIndent = (std::min)(prevIndent + markerWidth, kMaxListIndentSpaces);

    bool openParagraph = false; // the line above ends in a paragraph that a blank line has not closed
    for (bool first = true; index < children.size(); ++index, first = false) {
        const json& c = children[index];
        const std::string type = c.is_object() ? StringField(c, "type") : std::string();
        if (first && type == "paragraph") {
            ReportBlockMarks(c, s);
            if (taskItem) {
                EmitParagraphInlineSkipTaskPrefix(ContentOf(c), s);
            } else {
                EmitInlineRun(ContentOf(c), s.out, s.lostFormatting);
            }
            s.out << "\n";
            openParagraph = true;
            continue;
        }
        if (openParagraph && JoinsParagraphAbove(c))
            s.out << "\n";
        s.listIndent = itemIndent;
        if (first) {
            EmitBlockAfterMarker(c, s);
        } else {
            EmitAdfBlock(c, s);
        }
        s.listIndent = prevIndent;
        openParagraph = type == "bulletList" || type == "orderedList";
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
                InlineMdOut o(s.out, s.lostFormatting);
                EmitInlineText(ch, o);
                o.Flush();
            } else {
                AddUniqueName(s.lostFormatting, "media " + StringField(ch, "type")); // its caption
            }
        }
    }
    s.out << "\n\n";
}

// Writes the blocks `emit` produces with `prefix` at the start of each line, the indent or "> " of the block they
// sit in. A blank line gets the prefix without its trailing spaces, so a quote goes on and nothing trails.
template <typename Emit> void EmitPrefixedLines(AdfWalkState& s, const std::string& prefix, Emit emit) {
    std::ostringstream outer;
    outer.swap(s.out);
    const int prevIndent = s.listIndent;
    s.listIndent = 0;
    emit();
    s.listIndent = prevIndent;
    outer.swap(s.out);
    std::string text = outer.str();
    text.erase(text.find_last_not_of('\n') + 1); // npos + 1 is 0: nothing but line ends
    if (text.empty())
        return;
    const std::string blank = prefix.substr(0, prefix.find_last_not_of(' ') + 1);
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t end = (std::min)(text.find('\n', start), text.size());
        s.out << (end == start ? blank : prefix);
        s.out.write(text.data() + start, static_cast<std::streamsize>(end - start));
        s.out << '\n';
        start = end + 1;
    }
    s.out << '\n';
}

std::string ListIndentOf(const AdfWalkState& s) { return std::string(static_cast<std::size_t>(s.listIndent), ' '); }

void EmitAdfTable(const json& node, AdfWalkState& s) {
    if (s.listIndent == 0) {
        EmitMarkdownTable(node, s);
        return;
    }
    EmitPrefixedLines(s, ListIndentOf(s), [&] { EmitMarkdownTable(node, s); });
}

void EmitAdfCodeBlock(const json& node, AdfWalkState& s) {
    std::string code;
    const json& content = ContentOf(node);
    if (content.is_array()) {
        for (const json& c : content) {
            if (StringField(c, "type") == "text")
                code += StringField(c, "text");
        }
    }
    std::string block;
    AppendFencedCode(block, WithNewlinesOnly(std::move(code)), StringField(AttrsOf(node), "language"), ListIndentOf(s));
    s.out << block << "\n\n";
}

void EmitAdfBlockquote(const json& node, AdfWalkState& s) {
    if (s.insideBlockquote) {
        EmitAdfChildren(node, s); // one level only: ADF has no quote inside a quote
        return;
    }
    s.insideBlockquote = true;
    EmitPrefixedLines(s, ListIndentOf(s) + "> ", [&] { EmitAdfChildren(node, s); });
    s.insideBlockquote = false;
}

void EmitAdfRule(const json&, AdfWalkState& s) {
    AppendIndent(s.out, s.listIndent);
    s.out << "---\n\n";
}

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
    std::string codeLang;      // <code class="language-x">
    int listStart = 1;         // <ol start>
    // Formatting on the tag that Markdown cannot hold.
    bool colored = false;
    bool aligned = false;
    bool textStyled = false;
    bool merged = false; // colspan / rowspan above 1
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

// The value of an HTML attribute that holds a small number (list start, column span), or `def`.
int HtmlIntAttribute(const std::string& value, int def) {
    if (value.empty() || value.size() > 9 ||
        !std::all_of(value.begin(), value.end(), [](char ch) { return ch >= '0' && ch <= '9'; }))
        return def;
    return std::stoi(value);
}

std::string CssWord(const std::string& text) { return ToLowerAsciiCopy(TrimCopyAsciiWhitespace(text)); }

// True for a CSS value that sets nothing. Plane writes "color: null" on every table cell.
bool IsUnsetCssValue(const std::string& value) {
    static const std::array<const char*, 12> kUnset = {{"", "null", "none", "undefined", "inherit", "initial", "unset",
                                                        "transparent", "normal", "left", "start", "baseline"}};
    return std::any_of(kUnset.begin(), kUnset.end(), [&value](const char* unset) { return value == unset; });
}

// Note what the declarations of a style attribute set.
void NoteHtmlStyle(const std::string& style, HtmlTagToken& outTok) {
    std::size_t start = 0;
    while (start < style.size()) {
        const std::size_t end = (std::min)(style.find(';', start), style.size());
        const std::size_t colon = style.find(':', start);
        if (colon < end) {
            const std::string property = CssWord(style.substr(start, colon - start));
            if (!IsUnsetCssValue(CssWord(style.substr(colon + 1, end - colon - 1)))) {
                outTok.colored =
                    outTok.colored || property == "color" || property == "background" || property == "background-color";
                outTok.aligned = outTok.aligned || property == "text-align";
                outTok.textStyled = outTok.textStyled || property == "font" || property.compare(0, 5, "font-") == 0 ||
                                    property.compare(0, 15, "text-decoration") == 0 || property == "vertical-align";
            }
        }
        start = end + 1;
    }
}

// Note the formatting an attribute sets, so its loss can be reported. Layout that Markdown never carried and that
// an editor writes on every table (widths) is left out.
void NoteHtmlFormattingAttribute(const std::string& attrName, const std::string& attrValue, HtmlTagToken& outTok) {
    if (attrValue.empty())
        return;
    if (attrName == "style") {
        NoteHtmlStyle(DecodeHtmlEntities(attrValue), outTok);
    } else if (attrName == "data-text-color" || attrName == "data-background-color" || attrName == "color" ||
               attrName == "bgcolor") {
        outTok.colored = true;
    } else if (attrName == "align" || attrName == "data-text-align") {
        outTok.aligned = outTok.aligned || (attrValue != "left" && attrValue != "start");
    } else if (attrName == "colspan" || attrName == "rowspan") {
        outTok.merged = outTok.merged || HtmlIntAttribute(attrValue, 1) > 1;
    }
}

// Apply one parsed attribute to the token, decoding entities for the subset we
// care about: anchor href, image src and alt, code language and list start.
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
    if (attrName == "start" && outTok.name == "ol") {
        outTok.listStart = HtmlIntAttribute(attrValue, 1);
    }
    if (attrName == "class" && outTok.name == "code") {
        static const std::string kPrefix = "language-";
        const std::string classes = DecodeHtmlEntities(attrValue);
        const size_t at = classes.find(kPrefix);
        if (at != std::string::npos) {
            const size_t from = at + kPrefix.size();
            outTok.codeLang = classes.substr(from, classes.find_first_of(" \t\r\n", from) - from);
        }
    }
    NoteHtmlFormattingAttribute(attrName, attrValue, outTok);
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

// What is open around a point of the document. HtmlMdCtx::push derives each frame's from the one below it, so no
// question about the open tags walks the stack: a hostile document can open thousands.
struct HtmlMdScope {
    // Index + 1 on the stack of the innermost open tag of a kind; 0 when none is open.
    size_t item = 0;            // li
    size_t list = 0;            // ul, ol
    size_t container = 0;       // li or blockquote
    size_t cellBlock = 0;       // li, td or th
    size_t itemAroundQuote = 0; // the li that holds the innermost blockquote
    bool quote = false;
    bool quoteAroundContainer = false; // a blockquote holds `container`
    bool inlineMark = false;           // a mark or link that a blank line would end
    bool code = false;                 // code or pre
};

// One open element on the parse stack.
struct HtmlMdFrame {
    std::string tag;
    int olCounter = 0; // <ol> running index; reused on <a> frames as a 1-based linkHrefs index.
    int listIndent = 0;
    int contentIndent = 0; // <li>: the column its text starts at, where a further block of the item must start too
    HtmlMdScope scope;     // set by HtmlMdCtx::push, this element included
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
    // Text of the open <pre>, written as one fence when it closes.
    std::string preAcc;
    std::string preLang;
    std::vector<std::string> lostFormatting;
    int tableNest = 0;
    bool fellBack = false;
    // Decoded text not yet written to the current sink. It is held until the next markup so a run split
    // by tags that emit nothing (span, u, unknown tags) is escaped as one: an entity reference split
    // across two chunks would otherwise re-form in the joined Markdown. Code and pre text stay verbatim,
    // since md4c reads no entity reference or escape there.
    std::string pendingText;
    bool pendingVerbatim = false;
    bool escapeLineStarts = false; ///< see MayReadAsRawHtml

    HtmlMdCtx() { outPtrStack.push_back(&buffer); }

    HtmlMdScope scope() const { return stack.empty() ? HtmlMdScope() : stack.back().scope; }

    void push(HtmlMdFrame frame) {
        HtmlMdScope open = scope();
        const std::string& tag = frame.tag;
        const size_t self = stack.size() + 1;
        if (tag == "li" || tag == "blockquote") {
            open.quoteAroundContainer = open.quote;
            open.container = self;
        }
        if (tag == "li") {
            open.item = self;
            open.cellBlock = self;
        } else if (tag == "blockquote") {
            open.itemAroundQuote = open.item;
            open.quote = true;
        } else if (tag == "ul" || tag == "ol") {
            open.list = self;
        } else if (tag == "td" || tag == "th") {
            open.cellBlock = self;
        } else if (tag == "code" || tag == "pre") {
            open.code = true;
        }
        open.inlineMark = open.inlineMark || tag == "a" || !HtmlInlineOpenMd(tag).empty();
        frame.scope = open;
        stack.push_back(std::move(frame));
    }

    void appendText(const std::string& decoded, bool verbatim) {
        if (pendingVerbatim != verbatim)
            flushText();
        pendingText += decoded;
        pendingVerbatim = verbatim;
    }

    void flushText() {
        if (pendingText.empty())
            return;
        const size_t firstText = pendingText.find_first_not_of(" \t\r\n");
        if (firstText != std::string::npos && !pendingVerbatim && startLooseText())
            pendingText.erase(0, firstText);
        std::string& sink = *outPtrStack.back();
        if (pendingVerbatim) {
            sink += pendingText;
        } else if (insideCell()) {
            std::string escaped;
            AppendMdTextEscapingEntities(escaped, pendingText);
            const std::size_t last = sink.find_last_not_of(' '); // spaces before a block's text are trimmed later
            sink += EscapeMdCellText(escaped, last == std::string::npos || sink[last] == '\n');
        } else if (escapeLineStarts) {
            std::string escaped;
            AppendMdTextEscapingEntities(escaped, pendingText);
            appendEscapingLineStarts(sink, escaped);
        } else {
            AppendMdTextEscapingEntities(sink, pendingText);
        }
        pendingText.clear();
    }

    // White space other than a line break, as std::isspace: what a save skips to see whether a value starts with '<'.
    static bool isInlineBlank(char ch) { return ch != '\n' && std::isspace(static_cast<unsigned char>(ch)) != 0; }

    // Appends `text` with a backslash before each '<' that starts a line.
    static void appendEscapingLineStarts(std::string& sink, const std::string& text) {
        size_t before = sink.size();
        while (before > 0 && isInlineBlank(sink[before - 1]))
            --before;
        bool lineStart = before == 0 || sink[before - 1] == '\n';
        for (const char ch : text) {
            if (ch == '<' && lineStart)
                sink += '\\';
            sink += ch;
            lineStart = ch == '\n' || (lineStart && isInlineBlank(ch));
        }
    }

    bool insideCell() const { return outPtrStack.back() == &cellAcc; }
    bool insidePre() const { return outPtrStack.back() == &preAcc; }
    void reportLost(const char* formatting) { AddUniqueName(lostFormatting, formatting); }

    // True where the next character starts a line.
    bool atLineStart() const { return outPtrStack.back()->empty() || outPtrStack.back()->back() == '\n'; }

    // The start of every line of a block that sits in the innermost open list item or quote: without it the line
    // would leave that item or quote. `lossy` is set where the containers around that one have no form here.
    std::string containerPrefix(bool& lossy) const {
        const HtmlMdScope open = scope();
        lossy = false;
        if (insideCell() || open.container == 0)
            return std::string();
        lossy = open.quoteAroundContainer;
        const auto indentOf = [this](size_t item) {
            return std::string(item == 0 ? 0 : static_cast<size_t>(stack[item - 1].contentIndent), ' ');
        };
        if (open.container == open.item)
            return indentOf(open.item);
        return indentOf(open.itemAroundQuote) + "> ";
    }

    // True right after a list or quote marker, which stands in for the prefix of the block that follows.
    bool afterMarker() const {
        const std::string& sink = *outPtrStack.back();
        const size_t newline = sink.rfind('\n');
        size_t pos = sink.find_first_not_of(' ', newline == std::string::npos ? 0 : newline + 1);
        if (pos == std::string::npos || sink.back() != ' ')
            return false; // an empty line, or text: a marker is followed by a space
        while (pos < sink.size()) {
            const size_t length = sink[pos] == '>' || sink[pos] == ' '
                                      ? 1
                                      : ReadMdCellMarker(sink.data() + pos, sink.size() - pos).length;
            if (length == 0)
                return false;
            pos += length;
        }
        return true;
    }

    // Starts a block on a line of its own, in the same list item or quote as the text above it.
    void writePrefix(const std::string& prefix) {
        std::string& sink = *outPtrStack.back();
        if (prefix.find('>') != std::string::npos && sink.size() >= 2 &&
            sink.compare(sink.size() - 2, 2, "\n\n") == 0) {
            sink.erase(sink.find_last_not_of('\n') + 1); // a blank line would end the quote
            sink += '\n' + prefix.substr(0, prefix.find_last_not_of(' ') + 1) + '\n';
        }
        sink += prefix;
    }

    // Called where a block (p, div, heading, quote) opens: its first line needs the container's prefix, except right
    // after the list or quote marker, which stands in for it.
    void startBlock() {
        flushText();
        if (insideCell()) {
            joinCellItemParagraph();
            return;
        }
        bool lossy = false;
        const std::string prefix = containerPrefix(lossy);
        if (!atLineStart() && !scope().inlineMark && !afterMarker())
            *outPtrStack.back() += "\n\n"; // right after text, the block would become part of it
        if (prefix.empty() || !atLineStart())
            return;
        if (lossy)
            reportLost("nested quote");
        writePrefix(prefix);
    }

    // Text that follows a block of a list item or quote directly, without a tag of its own, needs the prefix too.
    // Returns true when it wrote one.
    bool startLooseText() {
        if (insideCell() || insidePre())
            return false;
        std::string& sink = *outPtrStack.back();
        const size_t last = sink.find_last_not_of(' ');
        if (last == std::string::npos || last == 0 || sink[last] != '\n' || sink[last - 1] != '\n')
            return false;
        bool lossy = false;
        const std::string prefix = containerPrefix(lossy);
        if (prefix.empty())
            return false;
        if (lossy)
            reportLost("nested quote");
        sink.erase(last + 1);
        writePrefix(prefix);
        return true;
    }

    // A further paragraph of a list item in a table cell is a line break in it: on a line of its own it would become
    // the next block of the cell.
    void joinCellItemParagraph() {
        const HtmlMdScope open = scope();
        if (open.item == 0 || open.cellBlock != open.item)
            return;
        std::string& sink = *outPtrStack.back();
        const size_t textEnd = sink.find_last_not_of(" \n") + 1;
        if (sink.find('\n', textEnd) == std::string::npos)
            return;
        sink.erase(textEnd);
        sink += kMdCellLineBreak;
    }

    // Called before inline markup: a backslash at the end of the text before it would escape it.
    void prepareInlineMarkup() {
        if (pendingText.find_first_not_of(" \t\r\n") == std::string::npos && startLooseText())
            pendingText.clear();
        if (!pendingVerbatim && !insideCell()) // EscapeMdCellText does it for a cell
            DoubleTrailingBackslashes(pendingText);
    }

    // The current sink, for markup: pending text is written first.
    std::string& tail() {
        flushText();
        return *outPtrStack.back();
    }

    bool insideCode() const { return scope().code; }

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

using HtmlTagHandler = void (*)(HtmlMdCtx&, const HtmlTagToken&);

// Open-tag handlers.

void HtmlOpenTable(HtmlMdCtx& c, const HtmlTagToken&) {
    if (c.tableNest > 0) {
        c.fellBack = true;
        return;
    }
    ++c.tableNest;
    bool lossy = false;
    if (!c.containerPrefix(lossy).empty())
        c.reportLost("table in a list or quote");
    c.flushBuffer(true);
    c.tableRows.clear();
    c.push({"table", 0, 0});
}

void HtmlOpenTableSection(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.push({tok.name, 0, 0}); // thead / tbody
}

void HtmlOpenTr(HtmlMdCtx& c, const HtmlTagToken&) {
    c.tableRows.emplace_back();
    c.push({"tr", 0, 0});
}

// A cell in Markdown is one line (MarkdownConvert_Internal.h, "Table cells"): `md` holds one block per line.
std::string JoinHtmlCellLines(HtmlMdCtx& c, const std::string& md) {
    std::string joined;
    size_t start = 0;
    while (start < md.size()) {
        const size_t newline = md.find('\n', start);
        const size_t end = newline == std::string::npos ? md.size() : newline;
        const size_t first = md.find_first_not_of(' ', start);
        if (first != std::string::npos && first < end) {
            const std::string line(md, first, md.find_last_not_of(' ', end - 1) + 1 - first);
            // Text that reads as a marker is escaped, so this is an item of a list, without any text.
            const MdCellMarker marker = ReadMdCellMarker(md.data() + first, end - first);
            if (marker.length > line.size()) {
                c.reportLost("empty list item");
            } else {
                if (!joined.empty())
                    joined += kMdCellBlockBreak;
                joined += line;
            }
        }
        start = end + 1;
    }
    return joined;
}

void HtmlOpenCell(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.flushText();
    c.cellAcc.clear();
    c.outPtrStack.push_back(&c.cellAcc);
    c.push({tok.name, 0, 0}); // td / th
}

void HtmlOpenBlock(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.startBlock();
    c.push({tok.name, 0, 0}); // p / div
}

void HtmlOpenHeading(HtmlMdCtx& c, const HtmlTagToken& tok) {
    if (c.insideCell()) {
        c.reportLost("heading in a table cell");
        c.push({tok.name, 0, 0});
        return;
    }
    c.startBlock();
    c.push({tok.name, 0, 0});
    const int level = tok.name[1] - '0';
    for (int i = 0; i < level; ++i)
        c.tail() += '#';
    c.tail() += ' ';
}

void HtmlOpenList(HtmlMdCtx& c, const HtmlTagToken& tok) {
    HtmlMdFrame f{tok.name, 0, 0}; // ul / ol
    if (!c.stack.empty())
        f.listIndent = c.stack.back().tag == "li" ? c.stack.back().contentIndent : c.stack.back().listIndent + 2;
    if (f.listIndent > kMaxListIndentSpaces) {
        f.listIndent = kMaxListIndentSpaces;
        c.reportLost("deeply nested list");
    }
    f.olCounter = tok.listStart - 1;
    const HtmlMdScope open = c.scope();
    const bool nested = open.list != 0;
    if (c.insideCell() && nested)
        c.reportLost("nested list in a table cell");
    if (open.quote)
        c.reportLost("list in a quote");
    c.flushText();
    if (!nested && !c.insideCell() && !c.atLineStart() && !c.afterMarker())
        c.tail() += "\n"; // right below text, the marker of an empty item would make it a heading
    c.push(f);
    c.tail() += "\n";
}

void HtmlOpenLi(HtmlMdCtx& c, const HtmlTagToken&) {
    HtmlMdFrame f{"li", 0, 0};
    if (!c.stack.empty())
        f.listIndent = c.stack.back().listIndent;
    c.push(f);
    const size_t liIndex = c.stack.size() - 1;
    c.stack[liIndex].contentIndent = f.listIndent + 2;
    for (int i = 0; i < f.listIndent; ++i)
        c.tail() += ' ';
    const size_t listIndex = c.scope().list; // + 1
    if (listIndex != 0 && c.stack[listIndex - 1].tag == "ol") {
        const std::string marker = std::to_string(++c.stack[listIndex - 1].olCounter) + ". ";
        c.stack[liIndex].contentIndent = f.listIndent + static_cast<int>(marker.size());
        c.tail() += marker;
    } else if (listIndex != 0 || c.stack.size() == 1) {
        c.tail() += "- ";
    }
}

void HtmlOpenBlockquote(HtmlMdCtx& c, const HtmlTagToken&) {
    if (c.insideCell()) {
        c.reportLost("quote in a table cell");
        c.push({"blockquote", 0, 0});
        return;
    }
    c.startBlock();
    c.push({"blockquote", 0, 0});
    c.tail() += "> ";
}

// The text of a <pre> is collected as it is and written as one fence by HtmlClosePre: only then is it known how
// long the fence must be. Tags inside it are handled by HtmlTagInsidePre.
void HtmlOpenPre(HtmlMdCtx& c, const HtmlTagToken&) {
    c.flushText();
    if (c.insideCell())
        c.fellBack = true; // a pipe-table cell cannot hold a code block
    c.preAcc.clear();
    c.preLang.clear();
    c.push({"pre", 0, 0});
    c.outPtrStack.push_back(&c.preAcc);
}

// <u> emits nothing, so it leaves the pending text run open.
void AppendHtmlInlineMark(HtmlMdCtx& c, const std::string& tag) {
    const std::string md = HtmlInlineOpenMd(tag);
    if (!md.empty()) {
        c.prepareInlineMarkup();
        c.tail() += md;
    }
}

void HtmlOpenInlineMark(HtmlMdCtx& c, const HtmlTagToken& tok) {
    if (tok.name == "u")
        c.reportLost("underline");
    c.push({tok.name, 0, 0});
    AppendHtmlInlineMark(c, tok.name);
}

void HtmlOpenAnchor(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.push({"a", 0, 0});
    if (!c.pendingVerbatim && !c.pendingText.empty() && c.pendingText.back() == '!') {
        c.pendingText.pop_back(); // "![" would make the link an image
        c.prepareInlineMarkup();
        c.tail() += "\\!";
    }
    c.prepareInlineMarkup();
    c.tail() += "[";
    c.linkHrefs.push_back(tok.href);
    c.stack.back().olCounter = static_cast<int>(c.linkHrefs.size());
}

void HtmlOpenSpan(HtmlMdCtx& c, const HtmlTagToken&) { c.push({"span", 0, 0}); }

// Void-tag handlers (br / hr / img).

void HtmlVoidBr(HtmlMdCtx& c, const HtmlTagToken&) {
    if (c.insideCell() && c.insideCode()) {
        c.reportLost("line break in code");
        c.appendText(" ", true); // a tag in a code span is code
        return;
    }
    c.tail() += c.insideCell() ? kMdCellLineBreak : "  \n";
}

void HtmlVoidHr(HtmlMdCtx& c, const HtmlTagToken&) {
    c.flushText();
    if (c.insideCell()) {
        c.reportLost("rule in a table cell");
        c.tail() += "\n";
        return;
    }
    bool lossy = false;
    const std::string prefix = c.containerPrefix(lossy);
    std::string& sink = c.tail();
    if (c.afterMarker()) {
        sink += "***\n\n"; // "- ---" would be a rule without the item
        return;
    }
    if (!c.atLineStart())
        sink += "\n\n"; // right below text, dashes would make it a heading
    if (lossy)
        c.reportLost("nested quote");
    c.writePrefix(prefix);
    sink += "---\n\n";
}

void HtmlVoidImg(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.prepareInlineMarkup();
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
            c.tableRows.back().push_back(JoinHtmlCellLines(c, finished));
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
    c.flushText();                    // while the block it belongs to is still open
    HtmlCloseGenericPop(c, tok.name); // p / div / h1-h6 / blockquote all emit "\n\n"
    c.tail() += "\n\n";
}

void HtmlCloseLi(HtmlMdCtx& c, const HtmlTagToken&) {
    c.flushText(); // while the block it belongs to is still open
    HtmlCloseGenericPop(c, "li");
    c.tail() += "\n";
}

void HtmlCloseList(HtmlMdCtx& c, const HtmlTagToken& tok) {
    HtmlCloseGenericPop(c, tok.name); // ul / ol
    c.flushBuffer(true);
}

void HtmlClosePre(HtmlMdCtx& c, const HtmlTagToken&) {
    if (!c.insidePre())
        return; // a stray </pre>
    c.flushText();
    c.outPtrStack.pop_back();
    HtmlCloseGenericPop(c, "pre");
    bool lossy = false;
    const std::string prefix = c.containerPrefix(lossy);
    if (lossy)
        c.reportLost("nested quote");
    std::string& sink = c.tail();
    std::string fence;
    AppendFencedCode(fence, c.preAcc, c.preLang, prefix);
    if (lossy || !c.afterMarker()) { // a marker stands in for the first prefix
        const bool inQuote = prefix.find('>') != std::string::npos;
        if (!inQuote || !c.atLineStart())
            sink += '\n';
        c.writePrefix(prefix);
    }
    sink.append(fence, prefix.size(), std::string::npos);
    sink += "\n\n";
    c.preAcc.clear();
}

// Tags inside <pre> do not become Markdown: a fence holds plain text only. The writer's own <code> wrapper names
// the language, <br> is a line break, and the text of anything else is kept.
void HtmlTagInsidePre(HtmlMdCtx& c, const HtmlTagToken& tok) {
    if (tok.isClose) {
        if (tok.name == "pre")
            HtmlClosePre(c, tok);
        return;
    }
    if (tok.name == "br") {
        c.appendText("\n", true);
    } else if (tok.name == "code") {
        if (c.preLang.empty())
            c.preLang = tok.codeLang;
    } else if (tok.name != "span") {
        c.reportLost("formatting inside code");
    }
}

// Report the formatting on an allowed tag that Markdown cannot hold.
void ReportLostHtmlFormatting(HtmlMdCtx& c, const HtmlTagToken& tok) {
    if (tok.colored)
        c.reportLost("color");
    if (tok.aligned)
        c.reportLost("alignment");
    if (tok.textStyled)
        c.reportLost("text style");
    if (tok.merged)
        c.reportLost("merged table cells");
}

void HtmlCloseInlineMark(HtmlMdCtx& c, const HtmlTagToken& tok) {
    HtmlCloseGenericPop(c, tok.name);
    AppendHtmlInlineMark(c, tok.name);
}

void HtmlCloseAnchor(HtmlMdCtx& c, const HtmlTagToken&) {
    const std::string href = HtmlCloseGenericPop(c, "a");
    c.prepareInlineMarkup();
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

// The backtick run that opens or closes a fence on the line at `pos` (after its indent and quote markers), or 0.
// A closing fence has nothing after the run.
size_t FenceRunAt(const std::string& md, size_t pos, bool closing) {
    pos = md.find_first_not_of("> ", pos);
    if (pos == std::string::npos)
        return 0;
    const size_t end = (std::min)(md.find_first_not_of('`', pos), md.size());
    if (end - pos < 3)
        return 0;
    // An opening fence may carry an info string without a backtick; a closing one stands alone.
    const size_t stop = (std::min)(md.find_first_of("`\n", end), md.size());
    const bool atLineEnd = stop == md.size() || md[stop] == '\n';
    return atLineEnd && (!closing || stop == end) ? end - pos : 0;
}

// Collapse runs of 3+ newlines down to 2 (paragraph break). Blank lines inside a code fence are code and stay.
std::string HtmlCollapseNewlines(const std::string& result) {
    std::string collapsed;
    collapsed.reserve(result.size());
    int newlineRun = 0;
    size_t fence = 0; // backticks of the open fence, or 0
    for (size_t i = 0; i < result.size(); ++i) {
        const char ch = result[i];
        if (i == 0 || result[i - 1] == '\n') {
            const size_t run = ch == '\n' ? 0 : FenceRunAt(result, i, fence != 0);
            if (fence == 0)
                fence = run;
            else if (run >= fence)
                fence = 0;
        }
        if (fence != 0) {
            newlineRun = ch == '\n' ? 1 : 0;
            collapsed += ch;
            continue;
        }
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

// True when a line of `md` starts with '<' and "</" occurs anywhere: a save would take it, or what is left after the
// lines above it are deleted, for raw HTML.
static bool MayReadAsRawHtml(const std::string& md) {
    if (md.find("</") == std::string::npos)
        return false;
    for (size_t lt = md.find('<'); lt != std::string::npos; lt = md.find('<', lt + 1)) {
        size_t before = lt;
        while (before > 0 && HtmlMdCtx::isInlineBlank(md[before - 1]))
            --before;
        if (before == 0 || md[before - 1] == '\n')
            return true;
    }
    return false;
}

static std::string ConvertHtmlToMarkdown(const std::string& html, bool escapeLineStarts, bool* outFellBack,
                                         std::vector<std::string>* outLostFormatting) {
    HtmlMdCtx c;
    c.escapeLineStarts = escapeLineStarts;
    const auto& allowed = HtmlAllowedTags();
    const auto& openHandlers = HtmlOpenHandlers();
    const auto& closeHandlers = HtmlCloseHandlers();

    size_t pos = 0;
    while (pos < html.size()) {
        if (html[pos] != '<') {
            const size_t lt = html.find('<', pos);
            const size_t end = (lt == std::string::npos) ? html.size() : lt;
            c.appendText(WithNewlinesOnly(DecodeHtmlEntities(html.substr(pos, end - pos))), c.insideCode());
            pos = end;
            continue;
        }

        HtmlTagToken tok;
        const size_t before = pos;
        if (!ParseHtmlTag(html, pos, tok, c.fellBack)) {
            std::string& sink = c.tail();
            if (c.escapeLineStarts && !c.insideCode() && !c.insideCell())
                HtmlMdCtx::appendEscapingLineStarts(sink, std::string(1, html[before]));
            else
                sink += html[before];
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

        if (c.insidePre()) {
            HtmlTagInsidePre(c, tok);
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
        ReportLostHtmlFormatting(c, tok);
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
    if (outLostFormatting)
        *outLostFormatting = std::move(c.lostFormatting);
    return HtmlCollapseNewlines(c.out.str());
}

std::string HtmlToMarkdown(const std::string& html, bool* outFellBack, std::vector<std::string>* outLostFormatting) {
    std::string md = ConvertHtmlToMarkdown(html, false, outFellBack, outLostFormatting);
    if (MayReadAsRawHtml(md)) // rare: the text itself talks about HTML
        md = ConvertHtmlToMarkdown(html, true, outFellBack, outLostFormatting);
    return md;
}

} // namespace md_detail
} // namespace MarkdownConvert
