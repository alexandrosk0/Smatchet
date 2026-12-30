// Markdown -> ADF (Atlassian Document Format JSON) engine, split out of the MarkdownConvert god
// file for the god-file-splits decomposition. Behavior-identical body move. Shared state plus the
// engine entry-point declarations live in the MarkdownConvert_Internal header.

#include "MarkdownConvert.h"
#include "MarkdownConvert_Internal.h"
#include "MarkdownTableCellPure.h"

#include "Logger.h"

extern "C" {
#include "md4c.h"
}

#include <nlohmann/json.hpp>

#include <algorithm>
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

/// Wrap contiguous runs of inline nodes (text / hardBreak / mention / emoji / mediaInline /
/// inlineCard) into paragraph blocks, leaving block nodes (lists, code, tables, ...) as siblings
/// in `arr`. Jira ADF requires list-item and table-cell content to be `block*` — and `paragraph`'s
/// own content is strictly `inline*`, so we cannot just wrap the whole array in one paragraph
/// when block siblings exist (that would put a bulletList inside paragraph and HTTP-400 the PUT).
void AdfWrapTopLevelInlineInParagraph(json* arr) {
    if (!arr || !arr->is_array() || arr->empty())
        return;
    auto isInline = [](const json& n) {
        if (!n.is_object())
            return false;
        const std::string t = n.value("type", std::string());
        return t == "text" || t == "hardBreak" || t == "mention" || t == "emoji" || t == "mediaInline" ||
               t == "inlineCard";
    };
    bool needsSplit = false;
    bool sawInline = false;
    bool sawBlock = false;
    for (const auto& child : *arr) {
        if (isInline(child))
            sawInline = true;
        else
            sawBlock = true;
        if (sawInline && sawBlock) {
            needsSplit = true;
            break;
        }
    }
    if (!sawInline)
        return;
    if (!needsSplit) {
        // All-inline → single paragraph wrap (the original fast path).
        json para = {{"type", "paragraph"}, {"content", *arr}};
        *arr = json::array({std::move(para)});
        return;
    }
    json result = json::array();
    json currentPara = json::array();
    auto flush = [&]() {
        if (!currentPara.empty()) {
            result.push_back(json{{"type", "paragraph"}, {"content", std::move(currentPara)}});
            currentPara = json::array();
        }
    };
    for (auto& child : *arr) {
        if (isInline(child)) {
            currentPara.push_back(child);
        } else {
            flush();
            result.push_back(child);
        }
    }
    flush();
    *arr = std::move(result);
}

// Markdown -> ADF (Atlassian Document Format JSON)

void AdfEmitText(AdfBuilder& b, const std::string& text) {
    if (text.empty())
        return;
    // Coalesce consecutive text emissions that share the same marks. md4c can emit several
    // text events for what the user types as a single run (each whitespace boundary, soft
    // breaks rendered as spaces, etc.); without coalescing the ADF ends up with one node
    // per token, which is structurally noisy and confuses downstream renderers.
    json* parent = b.topContent();
    if (parent && !parent->empty()) {
        json& prev = parent->back();
        if (prev.is_object() && prev.value("type", std::string()) == "text") {
            const bool prevHasMarks = prev.contains("marks");
            const bool curHasMarks = !b.markStack.empty();
            const bool sameMarks = (prevHasMarks == curHasMarks) && (!prevHasMarks || prev["marks"] == b.markStack);
            if (sameMarks) {
                prev["text"].get_ref<std::string&>() += text; // in place: one long text comes in many pieces
                return;
            }
        }
    }
    json node = {{"type", "text"}, {"text", text}};
    if (!b.markStack.empty()) {
        node["marks"] = b.markStack;
    }
    b.topContent()->push_back(std::move(node));
}

// Push a typed container node onto the current parent and open a child-content frame for it.
// Shared by the table cell/row/table cases. Mirrors the inline push pattern verbatim.
void AdfPushContainerWithChildren(AdfBuilder& b, json node) {
    auto* parent = b.topContent();
    parent->push_back(std::move(node));
    b.contentStack.push_back(&parent->back()["content"]);
}

void AdfEnterTableCell(AdfBuilder& b, const char* type) {
    AdfPushContainerWithChildren(b, {{"type", type}, {"content", json::array()}});
    b.inTableCell = true;
    b.cellBlocks = 0;
    b.cellMarker = CellListMarker{};
}

// Turns the inline nodes read since the last paragraph break of the cell into a paragraph, or into an item of the
// list right before them when they started with its marker.
void AdfFinishCellSegment(AdfBuilder& b) {
    json& cell = *b.topContent();
    const auto firstInline = cell.begin() + static_cast<json::difference_type>(b.cellBlocks);
    json inlines = json::array();
    std::move(firstInline, cell.end(), std::back_inserter(inlines));
    cell.erase(firstInline, cell.end());

    const CellListMarker marker = b.cellMarker;
    b.cellMarker = CellListMarker{};
    json paragraph = {{"type", "paragraph"}, {"content", std::move(inlines)}};
    if (marker.Length == 0) {
        cell.push_back(std::move(paragraph));
        b.cellBlocks = cell.size();
        return;
    }
    const char* const listType = marker.Ordered ? "orderedList" : "bulletList";
    const bool continues =
        !cell.empty() && cell.back()["type"] == listType && (!marker.Ordered || marker.Number == b.cellNextNumber);
    if (!continues) {
        json list = {{"type", listType}, {"content", json::array()}};
        if (marker.Ordered && marker.Number != 1) {
            list["attrs"] = {{"order", marker.Number}};
        }
        cell.push_back(std::move(list));
    }
    json item = {{"type", "listItem"}, {"content", json::array()}};
    item["content"].push_back(std::move(paragraph));
    cell.back()["content"].push_back(std::move(item));
    b.cellNextNumber = marker.Number + 1;
    b.cellBlocks = cell.size();
}

// Table block group (table, header/body wrappers, rows, header/data cells). Each pushes its own
// container (header/body wrappers are transparent) and returns true to signal the type is handled,
// so the main switch in AdfEnterBlock can early-return. Returns false for non-table block types.
bool AdfTryEnterTableBlock(AdfBuilder& b, MD_BLOCKTYPE type) {
    switch (type) {
    case MD_BLOCK_TABLE:
        AdfPushContainerWithChildren(b, {{"type", "table"},
                                         {"attrs", {{"layout", "default"}, {"isNumberColumnEnabled", false}}},
                                         {"content", json::array()}});
        return true;
    case MD_BLOCK_THEAD:
    case MD_BLOCK_TBODY:
        return true;
    case MD_BLOCK_TR:
        AdfPushContainerWithChildren(b, {{"type", "tableRow"}, {"content", json::array()}});
        return true;
    case MD_BLOCK_TH:
        AdfEnterTableCell(b, "tableHeader");
        return true;
    case MD_BLOCK_TD:
        AdfEnterTableCell(b, "tableCell");
        return true;
    default:
        return false;
    }
}

int AdfEnterBlock(MD_BLOCKTYPE type, void* detail, void* userdata) {
    auto& b = *static_cast<AdfBuilder*>(userdata);

    if (AdfTryEnterTableBlock(b, type)) {
        return 0;
    }

    json node;
    bool pushChildContent = true;
    switch (type) {
    case MD_BLOCK_DOC:
        return 0;
    case MD_BLOCK_QUOTE:
        // Suppress nested blockquote wrappers — Jira ADF rejects blockquote-inside-blockquote.
        // Inner content (paragraphs, lists) lands directly in the outer blockquote.
        if (b.blockquoteDepth > 0) {
            ++b.blockquoteDepth;
            return 0;
        }
        ++b.blockquoteDepth;
        node = {{"type", "blockquote"}, {"content", json::array()}};
        break;
    case MD_BLOCK_UL:
        node = {{"type", "bulletList"}, {"content", json::array()}};
        break;
    case MD_BLOCK_OL: {
        auto* d = static_cast<MD_BLOCK_OL_DETAIL*>(detail);
        node = {{"type", "orderedList"}, {"content", json::array()}};
        if (d && d->start != 1) {
            node["attrs"] = {{"order", static_cast<int>(d->start)}};
        }
        break;
    }
    case MD_BLOCK_LI: {
        node = {{"type", "listItem"}, {"content", json::array()}};
        auto* parent = b.topContent();
        parent->push_back(std::move(node));
        b.contentStack.push_back(&parent->back()["content"]);
        auto* lid = static_cast<MD_BLOCK_LI_DETAIL*>(detail);
        if (lid && lid->is_task) {
            const char tm = lid->task_mark;
            const bool done = (tm == 'x' || tm == 'X');
            AdfEmitText(b, done ? std::string("[x] ") : std::string("[ ] "));
        }
        return 0;
    }
    case MD_BLOCK_HR:
        node = {{"type", "rule"}};
        pushChildContent = false;
        break;
    case MD_BLOCK_H: {
        const auto* d = static_cast<const MD_BLOCK_H_DETAIL*>(detail);
        const int level = d ? static_cast<int>(d->level) : 1;
        node = {{"type", "heading"}, {"attrs", {{"level", level}}}, {"content", json::array()}};
        break;
    }
    case MD_BLOCK_CODE: {
        auto* d = static_cast<MD_BLOCK_CODE_DETAIL*>(detail);
        const std::string lang = d ? MdAttrToString(d->lang) : std::string();
        node = {{"type", "codeBlock"}, {"content", json::array()}};
        if (!lang.empty()) {
            node["attrs"] = {{"language", lang}};
        }
        ++b.codeBlockDepth;
        break;
    }
    case MD_BLOCK_P:
        node = {{"type", "paragraph"}, {"content", json::array()}};
        break;
    case MD_BLOCK_HTML:
        return 0;
    default:
        return 0;
    }

    auto* parent = b.topContent();
    parent->push_back(std::move(node));
    if (pushChildContent) {
        b.contentStack.push_back(&parent->back()["content"]);
    }
    return 0;
}

int AdfLeaveBlock(MD_BLOCKTYPE type, void* /*detail*/, void* userdata) {
    auto& b = *static_cast<AdfBuilder*>(userdata);

    switch (type) {
    case MD_BLOCK_DOC:
    case MD_BLOCK_HR:
    case MD_BLOCK_HTML:
    case MD_BLOCK_THEAD:
    case MD_BLOCK_TBODY:
        return 0;
    case MD_BLOCK_TH:
    case MD_BLOCK_TD:
        if (b.contentStack.size() > 1) {
            if (b.topContent()->size() > b.cellBlocks)
                AdfFinishCellSegment(b);
            b.contentStack.pop_back();
        }
        b.inTableCell = false;
        return 0;
    case MD_BLOCK_TR:
        if (b.contentStack.size() > 1)
            b.contentStack.pop_back();
        return 0;
    case MD_BLOCK_TABLE:
        if (b.contentStack.size() > 1)
            b.contentStack.pop_back();
        return 0;
    case MD_BLOCK_CODE:
        --b.codeBlockDepth;
        if (b.contentStack.size() > 1)
            b.contentStack.pop_back();
        return 0;
    case MD_BLOCK_QUOTE:
        // Pair with the enter-block depth bookkeeping; only pop the content stack for the
        // outermost blockquote (inner wrappers were suppressed and never pushed).
        if (b.blockquoteDepth > 0) {
            --b.blockquoteDepth;
            if (b.blockquoteDepth == 0 && b.contentStack.size() > 1)
                b.contentStack.pop_back();
        }
        return 0;
    case MD_BLOCK_LI: {
        if (b.contentStack.size() > 1) {
            AdfWrapTopLevelInlineInParagraph(b.contentStack.back());
            b.contentStack.pop_back();
        }
        return 0;
    }
    default:
        if (b.contentStack.size() > 1)
            b.contentStack.pop_back();
        return 0;
    }
}

int AdfEnterSpan(MD_SPANTYPE type, void* detail, void* userdata) {
    auto& b = *static_cast<AdfBuilder*>(userdata);
    switch (type) {
    case MD_SPAN_EM:
        b.markStack.push_back({{"type", "em"}});
        break;
    case MD_SPAN_STRONG:
        b.markStack.push_back({{"type", "strong"}});
        break;
    case MD_SPAN_DEL:
        b.markStack.push_back({{"type", "strike"}});
        break;
    case MD_SPAN_CODE:
        b.markStack.push_back({{"type", "code"}});
        break;
    case MD_SPAN_A: {
        const std::string href = MdLinkHref(detail);
        if (BeginLinkSpan(b, href, IsMdAutolink(detail))) {
            break; // a mention token: its text is captured and emitted as one node on leave
        }
        b.markStack.push_back({{"type", "link"}, {"attrs", {{"href", href}}}});
        break;
    }
    case MD_SPAN_IMG:
        EnterImageSpan(b.img, detail);
        break;
    default:
        break;
    }
    return 0;
}

// A closed mention token. A valid id becomes one ADF `mention` node (ADF carries no marks on it, so any outer
// emphasis is not applied); an invalid id leaves the display text as an ordinary run, never a link to `mention:`.
static void AdfEmitMention(AdfBuilder& b) {
    const MdMentionCapture& m = b.mention;
    if (!m.validId) {
        AdfEmitText(b, m.text);
        return;
    }
    const std::string text = m.text.empty() ? std::string("@") + m.id : m.text;
    b.topContent()->push_back(json{{"type", "mention"}, {"attrs", {{"id", m.id}, {"text", text}}}});
}

int AdfLeaveSpan(MD_SPANTYPE type, void* /*detail*/, void* userdata) {
    auto& b = *static_cast<AdfBuilder*>(userdata);
    switch (type) {
    case MD_SPAN_EM:
    case MD_SPAN_STRONG:
    case MD_SPAN_DEL:
    case MD_SPAN_CODE:
        if (!b.markStack.empty())
            b.markStack.pop_back();
        break;
    case MD_SPAN_A:
        switch (EndLinkSpan(b)) {
        case MdLinkKind::Mention:
            AdfEmitMention(b);
            break;
        case MdLinkKind::Suppressed:
            break;
        case MdLinkKind::Link:
            if (!b.markStack.empty())
                b.markStack.pop_back();
            break;
        }
        break;
    case MD_SPAN_IMG: {
        std::string src;
        std::string alt;
        if (LeaveImageSpan(b.img, src, alt)) {
            static const std::string kAttachmentPrefix = "attachment:";
            if (src.compare(0, kAttachmentPrefix.size(), kAttachmentPrefix) == 0) {
                if (src.size() == kAttachmentPrefix.size()) {
                    break; // `![](attachment:)` names no file; a mediaInline without an id fails validation
                }
                json attrs = json::object();
                attrs["type"] = "file";
                attrs["id"] = src.substr(kAttachmentPrefix.size());
                if (!alt.empty()) {
                    attrs["alt"] = std::move(alt);
                }
                b.topContent()->push_back(json{{"type", "mediaInline"}, {"attrs", std::move(attrs)}});
            } else {
                // External image URLs are not valid in Jira ADF `mediaInline` (which requires a
                // file-store `id`). Fall back to a text link so the URL is preserved and the
                // payload validates. The image-as-image is lost; the image-as-link is kept.
                const std::string display = alt.empty() ? src : alt;
                if (display.empty()) {
                    break; // `![]()`: ADF rejects a text node with empty text, failing the whole document
                }
                json mark = {{"type", "link"}, {"attrs", {{"href", src}}}};
                json textNode = {{"type", "text"}, {"text", display}, {"marks", json::array({std::move(mark)})}};
                b.topContent()->push_back(std::move(textNode));
            }
        }
        break;
    }
    default:
        break;
    }
    return 0;
}

// Plain text in a table cell: `<br>` ends the paragraph or list item and `<br/>` breaks its line. A list marker counts
// only at the very start of one, unescaped and outside any mark.
static void AdfEmitCellText(AdfBuilder& b, const MD_CHAR* text, MD_SIZE size) {
    MarkdownTableCell::SplitAtBreaks(
        text, size,
        [&b](const char* piece, std::size_t length) {
            std::size_t skip = 0;
            if (b.cellMarker.Length == 0 && b.topContent()->size() == b.cellBlocks && b.markStack.empty()) {
                b.cellMarker = MatchCellListMarker(piece, length);
                skip = b.cellMarker.Length;
            }
            AdfEmitText(b, std::string(piece + skip, length - skip));
        },
        [&b](bool inParagraph) {
            if (inParagraph) {
                b.topContent()->push_back({{"type", "hardBreak"}});
            } else {
                AdfFinishCellSegment(b);
            }
        });
}

int AdfTextCallback(MD_TEXTTYPE type, const MD_CHAR* text, MD_SIZE size, void* userdata) {
    auto& b = *static_cast<AdfBuilder*>(userdata);
    if (ConsumeNonEmittedMdText(b, "ADF", type, text, size) || CaptureMentionText(b, type, text, size)) {
        return 0;
    }

    if (type == MD_TEXT_BR) {
        b.topContent()->push_back({{"type", "hardBreak"}});
        return 0;
    }

    if (type == MD_TEXT_SOFTBR) {
        // Standard CommonMark renders soft breaks as spaces, but for a Jira description
        // editor that's surprising: the user pressed Enter and expected a visual line break.
        // Emit hardBreak so single-Enter behaves like a line break in the rendered ticket.
        // Double-Enter still produces a paragraph break (md4c emits MD_BLOCK_P open/close).
        b.topContent()->push_back({{"type", "hardBreak"}});
        return 0;
    }

    if (b.inTableCell && type == MD_TEXT_NORMAL) {
        AdfEmitCellText(b, text, size);
        return 0;
    }

    // ADF text is plain: an entity reference becomes the character it names (md4c reports none inside
    // code, which stays verbatim).
    std::string txt;
    if (type == MD_TEXT_ENTITY) {
        AppendDecodedMdEntity(txt, text, size);
    } else if (b.inTableCell && type == MD_TEXT_CODE) {
        MarkdownTableCell::AppendUnescapingPipes(txt, text, size);
    } else {
        txt.assign(text, size);
    }

    if (b.codeBlockDepth > 0) {
        // ADF codeBlock children are plain text — coalesce into a single text node so
        // multi-line blocks don't fragment into one node per parser chunk.
        json* parent = b.topContent();
        if (!parent->empty() && parent->back().value("type", std::string()) == "text") {
            parent->back()["text"] = parent->back()["text"].get<std::string>() + txt;
        } else {
            parent->push_back({{"type", "text"}, {"text", txt}});
        }
        return 0;
    }

    AdfEmitText(b, txt);
    return 0;
}

} // namespace md_detail
} // namespace MarkdownConvert
