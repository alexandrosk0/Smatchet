#include "Diagnostics/ReportTextSafety.h"

#include "StringUtil.h"

#include <algorithm>
#include <cstddef>

namespace smatchet {
namespace diagnostics {

namespace {

const std::size_t kMinFence = 3;

std::size_t RunLength(const std::string& text, std::size_t pos, char ch) {
    std::size_t end = pos;
    while (end < text.size() && text[end] == ch) {
        ++end;
    }
    return end - pos;
}

std::size_t LongestBacktickRun(const std::string& text) {
    std::size_t longest = 0;
    for (std::size_t i = text.find('`'); i != std::string::npos; i = text.find('`', i)) {
        const std::size_t run = RunLength(text, i, '`');
        longest = (std::max)(longest, run);
        i += run;
    }
    return longest;
}

// CommonMark's HTML blocks, by what ends them. Nothing in one is a code fence.
enum class HtmlBlock : unsigned char {
    None,
    Comment,     // -->
    CData,       // ]]>
    Instruction, // ?>
    Declaration, // >
    RawText,     // the end tag of any of pre, script, style, textarea
    UntilBlank   // a blank line: <details>, <div>, or a line that is one tag
};

bool IsLowerLetter(char c) { return c >= 'a' && c <= 'z'; }

bool IsRawTextTag(const std::string& name) {
    return name == "pre" || name == "script" || name == "style" || name == "textarea";
}

// Tags that start an HTML block whatever follows them on the line.
bool IsBlockTag(const std::string& name) {
    static const std::string kTags =
        " address article aside base basefont blockquote body caption center col colgroup dd details dialog dir div dl "
        "dt fieldset figcaption figure footer form frame frameset h1 h2 h3 h4 h5 h6 head header hr html iframe legend "
        "li link main menu menuitem nav noframes ol optgroup option p param search section summary table tbody td "
        "tfoot th thead title tr track ul ";
    return !name.empty() && kTags.find(" " + name + " ") != std::string::npos;
}

// Whether the line is one tag and nothing else, such as "<b class=x>". Not "<step 1>", "<a@b.co>" or "<http://x>".
// `nameEnd`: where its name ends.
bool IsLoneTag(const std::string& lower, std::size_t nameEnd) {
    const std::size_t last = lower.find_last_not_of(" \t");
    if (lower.find('>') != last || lower.find('<', 1) != std::string::npos) {
        return false;
    }
    const char first = lower[(std::min)(lower.find_first_not_of(" \t", nameEnd), last)];
    return IsLowerLetter(first) || first == '_' || first == '/' || first == '>';
}

// `lower` starts at the line's '<'. `afterBlank`: no paragraph runs up to this line.
HtmlBlock HtmlBlockStartedBy(const std::string& lower, bool afterBlank) {
    if (lower.compare(0, 4, "<!--") == 0) {
        return HtmlBlock::Comment;
    }
    if (lower.compare(0, 9, "<![cdata[") == 0) {
        return HtmlBlock::CData;
    }
    if (lower.compare(0, 2, "<?") == 0) {
        return HtmlBlock::Instruction;
    }
    if (lower.size() > 2 && lower[1] == '!' && IsLowerLetter(lower[2])) {
        return HtmlBlock::Declaration;
    }
    const bool endTag = lower.size() > 1 && lower[1] == '/';
    const std::size_t nameAt = endTag ? 2 : 1;
    std::size_t nameEnd = nameAt;
    while (nameEnd < lower.size() &&
           (IsLowerLetter(lower[nameEnd]) || (lower[nameEnd] >= '0' && lower[nameEnd] <= '9'))) {
        ++nameEnd;
    }
    const std::string name = lower.substr(nameAt, nameEnd - nameAt);
    const char next = nameEnd < lower.size() ? lower[nameEnd] : ' ';
    const bool nameEnds = next == ' ' || next == '\t' || next == '>' || next == '/';
    if (nameEnds && next != '/' && !endTag && IsRawTextTag(name)) {
        return HtmlBlock::RawText;
    }
    if (nameEnds && IsBlockTag(name)) {
        return HtmlBlock::UntilBlank;
    }
    return afterBlank && nameEnds && !name.empty() && IsLowerLetter(name[0]) && IsLoneTag(lower, nameEnd)
               ? HtmlBlock::UntilBlank
               : HtmlBlock::None;
}

bool EndsHtmlBlock(HtmlBlock block, const std::string& lower) {
    const auto has = [&lower](const char* end) { return lower.find(end) != std::string::npos; };
    switch (block) {
    case HtmlBlock::Comment:
        return has("-->");
    case HtmlBlock::CData:
        return has("]]>");
    case HtmlBlock::Instruction:
        return has("?>");
    case HtmlBlock::Declaration:
        return has(">");
    case HtmlBlock::RawText:
        return has("</pre>") || has("</script>") || has("</style>") || has("</textarea>");
    case HtmlBlock::UntilBlank:
        return lower.find_first_not_of(" \t") == std::string::npos;
    case HtmlBlock::None:
        break;
    }
    return true;
}

const char* ClosingText(HtmlBlock block) {
    switch (block) {
    case HtmlBlock::Comment:
        return "-->";
    case HtmlBlock::CData:
        return "]]>";
    case HtmlBlock::Instruction:
        return "?>";
    case HtmlBlock::Declaration:
        return ">";
    case HtmlBlock::RawText:
        return "</pre>";
    case HtmlBlock::UntilBlank: // a blank line follows the text anyway
    case HtmlBlock::None:
        break;
    }
    return "";
}

// What is open after the lines read so far. At most one of the two is set.
struct OpenBlock {
    std::string Fence; // with the indent of the line that opened it
    char FenceChar = '\0';
    std::size_t FenceLength = 0;
    HtmlBlock Html = HtmlBlock::None;
};

void ReadFenceLine(const std::string& line, std::size_t indent, OpenBlock& open) {
    const char ch = indent < line.size() ? line[indent] : '\0';
    if (ch != '`' && ch != '~') {
        return;
    }
    const std::size_t run = RunLength(line, indent, ch);
    if (run < kMinFence) {
        return;
    }
    if (open.FenceLength == 0) {
        if (ch == '`' && line.find('`', indent + run) != std::string::npos) {
            return; // inline code, not a fence
        }
        open.Fence = line.substr(0, indent + run);
        open.FenceChar = ch;
        open.FenceLength = run;
    } else if (ch == open.FenceChar && run >= open.FenceLength &&
               line.find_first_not_of(" \t", indent + run) == std::string::npos) {
        open = OpenBlock();
    }
}

void ReadLine(const std::string& line, bool afterBlank, OpenBlock& open) {
    if (open.Html != HtmlBlock::None) {
        if (EndsHtmlBlock(open.Html, ToLowerAsciiCopy(line))) {
            open = OpenBlock();
        }
        return;
    }
    const std::size_t indent = RunLength(line, 0, ' ');
    if (indent > 3) {
        return; // indented code or a continuation: no block starts or ends here
    }
    if (open.FenceLength == 0 && indent < line.size() && line[indent] == '<') {
        const std::string lower = ToLowerAsciiCopy(line.substr(indent));
        const HtmlBlock block = HtmlBlockStartedBy(lower, afterBlank);
        // "<!-->" is a whole comment, so the end may overlap the start.
        open.Html = EndsHtmlBlock(block, lower) ? HtmlBlock::None : block;
        return;
    }
    ReadFenceLine(line, indent, open);
}

} // namespace

std::string WithoutFences(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    std::size_t run = 0;
    for (const char c : text) {
        const bool fenceChar = c == '`' || c == '~';
        if (fenceChar && run + 1 == kMinFence) {
            out += ' ';
            run = 0;
        }
        run = fenceChar ? run + 1 : 0;
        out += c;
    }
    return out;
}

std::string FencedBlock(const std::string& text) {
    const std::string fence((std::max)(kMinFence, LongestBacktickRun(text) + 1), '`');
    std::string out = fence + "text\n" + text;
    if (!text.empty() && text.back() != '\n') {
        out += '\n';
    }
    return out + fence + "\n";
}

std::string ClosingLine(const std::string& text) {
    OpenBlock open;
    bool afterBlank = true;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t end = (std::min)(text.find_first_of("\r\n", pos), text.size());
        const std::string line = text.substr(pos, end - pos);
        ReadLine(line, afterBlank, open);
        afterBlank = line.find_first_not_of(" \t") == std::string::npos;
        const bool pair = end + 1 < text.size() && text[end] == '\r' && text[end + 1] == '\n'; // one line break
        pos = end + (pair ? 2 : 1);
    }
    return open.Html != HtmlBlock::None ? ClosingText(open.Html) : open.Fence;
}

} // namespace diagnostics
} // namespace smatchet
