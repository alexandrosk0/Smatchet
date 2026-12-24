// Markdown -> HTML (Plane subset) engine, split out of the MarkdownConvert god file for the
// god-file-splits decomposition. Behavior-identical body move. Shared state plus the engine
// entry-point declarations live in the MarkdownConvert_Internal header.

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

void HtmlEscape(std::ostringstream& out, const std::string& text) {
    for (char c : text) {
        switch (c) {
        case '&':
            out << "&amp;";
            break;
        case '<':
            out << "&lt;";
            break;
        case '>':
            out << "&gt;";
            break;
        case '"':
            out << "&quot;";
            break;
        case '\'':
            out << "&#39;";
            break;
        default:
            out << c;
        }
    }
}

void HtmlEscapeAttr(std::ostringstream& out, const std::string& text) {
    for (char c : text) {
        const char* escaped = HtmlAttrEscape(c);
        if (escaped) {
            out << escaped;
        } else {
            out << c;
        }
    }
}

// A table cell collects its blocks in b.out, one at a time, while the document waits in b.outsideCell.
static void HtmlEnterCell(HtmlBuilder& b, const char* openTag) {
    b.out << openTag;
    b.cell.Enter();
    b.cellBlocks.clear();
    b.cellMarker = MdCellMarker{};
    b.outsideCell.swap(b.out);
    b.out.str(std::string());
}

static void HtmlFinishCellBlock(HtmlBuilder& b) {
    b.cellBlocks.push_back({b.cellMarker, b.out.str()});
    b.out.str(std::string());
    b.cellMarker = MdCellMarker{};
}

// Writes the blocks of the finished cell. One plain block needs no paragraph around it.
static void HtmlLeaveCell(HtmlBuilder& b, const char* closeTag) {
    HtmlFinishCellBlock(b);
    b.cell.Leave();
    b.out.swap(b.outsideCell);
    if (b.cellBlocks.size() == 1 && b.cellBlocks.front().marker.length == 0) {
        b.out << b.cellBlocks.front().html << closeTag;
        return;
    }
    const auto closeList = [&b](char list) {
        if (list != '\0')
            b.out << (list == 'o' ? "</ol>" : "</ul>");
    };
    char openList = '\0'; // 'o' or 'u' while that list is open
    int nextNumber = 0;
    for (const HtmlBuilder::CellBlock& block : b.cellBlocks) {
        const bool item = block.marker.length != 0;
        const char list = !item ? '\0' : (block.marker.ordered ? 'o' : 'u');
        const bool continues = item && list == openList && (list == 'u' || block.marker.number == nextNumber);
        if (!continues)
            closeList(openList);
        if (item && !continues) {
            if (!block.marker.ordered)
                b.out << "<ul>";
            else if (block.marker.number == 1)
                b.out << "<ol>";
            else
                b.out << "<ol start=\"" << block.marker.number << "\">";
        }
        openList = list;
        nextNumber = block.marker.number + 1;
        b.out << (item ? "<li>" : "<p>") << block.html << (item ? "</li>" : "</p>");
    }
    closeList(openList);
    b.out << closeTag;
}

// Receives the pieces of a table cell's text (MdCellReader).
struct HtmlCellSink {
    HtmlBuilder& b;
    void CellText(const char* text, std::size_t size) { HtmlEscape(b.out, std::string(text, size)); }
    void CellBreak(MdCellBreak kind) {
        // Inside a link or emphasis the break stays in the block: an open tag cannot span two of them.
        if (kind == MdCellBreak::Block && b.cell.openSpans == 0)
            HtmlFinishCellBlock(b);
        else
            b.out << "<br/>";
    }
    void CellMarker(const MdCellMarker& marker) { b.cellMarker = marker; }
};

int HtmlEnterBlock(MD_BLOCKTYPE type, void* detail, void* userdata) {
    auto& b = *static_cast<HtmlBuilder*>(userdata);
    switch (type) {
    case MD_BLOCK_DOC:
        break;
    case MD_BLOCK_QUOTE:
        b.out << "<blockquote>";
        break;
    case MD_BLOCK_UL:
        b.out << "<ul>";
        break;
    case MD_BLOCK_OL: {
        auto* d = static_cast<MD_BLOCK_OL_DETAIL*>(detail);
        if (d && d->start != 1)
            b.out << "<ol start=\"" << d->start << "\">";
        else
            b.out << "<ol>";
        break;
    }
    case MD_BLOCK_LI:
        b.out << "<li>";
        break;
    case MD_BLOCK_HR:
        b.out << "<hr/>";
        break;
    case MD_BLOCK_H: {
        const auto* d = static_cast<const MD_BLOCK_H_DETAIL*>(detail);
        const int level = d ? static_cast<int>(d->level) : 1;
        b.out << "<h" << level << ">";
        break;
    }
    case MD_BLOCK_CODE: {
        auto* d = static_cast<MD_BLOCK_CODE_DETAIL*>(detail);
        const std::string lang = d ? MdAttrToString(d->lang) : std::string();
        b.out << "<pre><code";
        if (!lang.empty()) {
            b.out << " class=\"language-";
            HtmlEscapeAttr(b.out, lang);
            b.out << "\"";
        }
        b.out << ">";
        ++b.codeBlockDepth;
        break;
    }
    case MD_BLOCK_P:
        b.out << "<p>";
        break;
    case MD_BLOCK_TABLE:
        b.out << "<table>";
        break;
    case MD_BLOCK_THEAD:
        b.out << "<thead>";
        break;
    case MD_BLOCK_TBODY:
        b.out << "<tbody>";
        break;
    case MD_BLOCK_TR:
        b.out << "<tr>";
        break;
    case MD_BLOCK_TH:
        HtmlEnterCell(b, "<th>");
        break;
    case MD_BLOCK_TD:
        HtmlEnterCell(b, "<td>");
        break;
    default:
        break;
    }
    return 0;
}

int HtmlLeaveBlock(MD_BLOCKTYPE type, void* detail, void* userdata) {
    auto& b = *static_cast<HtmlBuilder*>(userdata);
    switch (type) {
    case MD_BLOCK_DOC:
    case MD_BLOCK_HR:
        break;
    case MD_BLOCK_QUOTE:
        b.out << "</blockquote>";
        break;
    case MD_BLOCK_UL:
        b.out << "</ul>";
        break;
    case MD_BLOCK_OL:
        b.out << "</ol>";
        break;
    case MD_BLOCK_LI:
        b.out << "</li>";
        break;
    case MD_BLOCK_H: {
        const auto* d = static_cast<const MD_BLOCK_H_DETAIL*>(detail);
        const int level = d ? static_cast<int>(d->level) : 1;
        b.out << "</h" << level << ">";
        break;
    }
    case MD_BLOCK_CODE:
        --b.codeBlockDepth;
        b.out << "</code></pre>";
        break;
    case MD_BLOCK_P:
        b.out << "</p>";
        break;
    case MD_BLOCK_TABLE:
        b.out << "</table>";
        break;
    case MD_BLOCK_THEAD:
        b.out << "</thead>";
        break;
    case MD_BLOCK_TBODY:
        b.out << "</tbody>";
        break;
    case MD_BLOCK_TR:
        b.out << "</tr>";
        break;
    case MD_BLOCK_TH:
        HtmlLeaveCell(b, "</th>");
        break;
    case MD_BLOCK_TD:
        HtmlLeaveCell(b, "</td>");
        break;
    default:
        break;
    }
    return 0;
}

int HtmlEnterSpan(MD_SPANTYPE type, void* detail, void* userdata) {
    auto& b = *static_cast<HtmlBuilder*>(userdata);
    b.cell.EnterSpan();
    switch (type) {
    case MD_SPAN_EM:
        b.out << "<em>";
        break;
    case MD_SPAN_STRONG:
        b.out << "<strong>";
        break;
    case MD_SPAN_DEL:
        b.out << "<s>";
        break;
    case MD_SPAN_CODE:
        b.out << "<code>";
        break;
    case MD_SPAN_A: {
        const std::string href = MdLinkHref(detail);
        if (BeginLinkSpan(b, href, IsMdAutolink(detail))) {
            break; // a mention token: written as plain `@Name` on leave, never as a link to `mention:`
        }
        b.out << "<a href=\"";
        HtmlEscapeAttr(b.out, href);
        b.out << "\">";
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

int HtmlLeaveSpan(MD_SPANTYPE type, void* /*detail*/, void* userdata) {
    auto& b = *static_cast<HtmlBuilder*>(userdata);
    b.cell.LeaveSpan();
    switch (type) {
    case MD_SPAN_EM:
        b.out << "</em>";
        break;
    case MD_SPAN_STRONG:
        b.out << "</strong>";
        break;
    case MD_SPAN_DEL:
        b.out << "</s>";
        break;
    case MD_SPAN_CODE:
        b.out << "</code>";
        break;
    case MD_SPAN_A:
        switch (EndLinkSpan(b)) {
        case MdLinkKind::Mention:
            // Same display text the ADF engine writes: an empty link text names the account by id.
            HtmlEscape(b.out, (b.mention.text.empty() && b.mention.validId) ? "@" + b.mention.id : b.mention.text);
            break;
        case MdLinkKind::Suppressed:
            break;
        case MdLinkKind::Link:
            b.out << "</a>";
            break;
        }
        break;
    case MD_SPAN_IMG: {
        std::string src;
        std::string alt;
        if (LeaveImageSpan(b.img, src, alt)) {
            b.out << "<img src=\"";
            HtmlEscapeAttr(b.out, src);
            // The alt text is already attribute-encoded (MdAltEncoding::HtmlAttribute).
            b.out << "\" alt=\"" << alt << "\"/>";
        }
        break;
    }
    default:
        break;
    }
    return 0;
}

// SMATCHET_DEVIATION(rule=duplication; reason=md4c callback skeleton (span switch tail, text callback head) both engines implement in the same order; the shared steps are in MarkdownConvert_Internal.h; owner=orchestrator; revisit=never)
int HtmlTextCallback(MD_TEXTTYPE type, const MD_CHAR* text, MD_SIZE size, void* userdata) {
    auto& b = *static_cast<HtmlBuilder*>(userdata);
    if (ConsumeNonEmittedMdText(b, "HTML", type, text, size) || CaptureMentionText(b, type, text, size)) {
        return 0;
    }
    if (type == MD_TEXT_BR) {
        b.out << "<br/>";
        return 0;
    }
    if (type == MD_TEXT_SOFTBR) {
        // See note in AdfTextCallback — emit a real line break so single-Enter behaves
        // intuitively in the editor rather than collapsing to a space.
        b.out << "<br/>";
        return 0;
    }
    if (b.cell.inCell && type == MD_TEXT_NORMAL) {
        HtmlCellSink sink{b};
        b.cell.Read(text, size, sink);
        return 0;
    }
    b.cell.atBlockStart = false;
    const std::string txt =
        b.cell.inCell && type == MD_TEXT_CODE ? UnescapeMdCellCode(text, size) : std::string(text, size);
    if (type == MD_TEXT_ENTITY) {
        // md4c verified the entity reference; passthrough.
        b.out << txt;
        return 0;
    }
    HtmlEscape(b.out, txt);
    return 0;
}

} // namespace md_detail
} // namespace MarkdownConvert
