// Public-API spine for the Markdown <-> ADF / HTML conversion pipeline. The engines were split
// into cohesive companion TUs (see the god-file-splits plan):
//   * MarkdownToAdf.cpp  — md4c -> ADF
//   * MarkdownToHtml.cpp — md4c -> HTML
//   * AdfToMarkdown.cpp  — ADF -> Markdown walker + HTML-subset -> Markdown state machine
// This file owns only the public entry points, the shared md4c parser-flag source of truth, and
// the md4c debug-log shim; the engine state + callbacks live under MarkdownConvert::md_detail
// (declared in MarkdownConvert_Internal.h). Body moves are behavior-identical.

#include "MarkdownConvert.h"
#include "MarkdownConvert_Internal.h"

#include "Logger.h"

extern "C" {
#include "md4c.h"
}

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

using nlohmann::json;

namespace MarkdownConvert {

unsigned Md4cParserFlags() noexcept {
    return MD_FLAG_TABLES | MD_FLAG_STRIKETHROUGH | MD_FLAG_TASKLISTS | MD_FLAG_PERMISSIVEAUTOLINKS | MD_FLAG_NOHTML |
           MD_FLAG_NOINDENTEDCODEBLOCKS;
}

namespace {

extern "C" void Md4cDebugLogShim(const char* msg, void* /*userdata*/) {
    if (msg && msg[0] != '\0') {
        LOG_DEBUG("md4c: %s", msg);
    }
}

} // namespace

// Public API

nlohmann::json MarkdownToAdf(const std::string& md) {
    md_detail::AdfBuilder builder;

    MD_PARSER parser{};
    parser.abi_version = 0;
    parser.flags = Md4cParserFlags();
    parser.enter_block = md_detail::AdfEnterBlock;
    parser.leave_block = md_detail::AdfLeaveBlock;
    parser.enter_span = md_detail::SpanOutsideImageDescription<md_detail::AdfBuilder, md_detail::AdfEnterSpan>;
    parser.leave_span = md_detail::SpanOutsideImageDescription<md_detail::AdfBuilder, md_detail::AdfLeaveSpan>;
    parser.text = md_detail::AdfTextCallback;
    parser.debug_log = Md4cDebugLogShim;
    parser.syntax = nullptr;

    md_parse(md.data(), static_cast<MD_SIZE>(md.size()), &parser, &builder);
    return builder.doc;
}

std::string AdfToMarkdown(const nlohmann::json& adf, std::vector<std::string>* outDroppedNodeTypes,
                          bool emitMentionTokens, std::vector<std::string>* outLostFormatting) {
    // Scoped per-thread switch for the inline mention emitter (restored on every exit, so a nested or later call
    // on this thread sees its own setting).
    struct MentionFlagScope {
        bool saved;
        explicit MentionFlagScope(bool on) : saved(md_detail::EmitMentionTokensFlag()) {
            md_detail::EmitMentionTokensFlag() = on;
        }
        ~MentionFlagScope() { md_detail::EmitMentionTokensFlag() = saved; }
        MentionFlagScope(const MentionFlagScope&) = delete;
        MentionFlagScope& operator=(const MentionFlagScope&) = delete;
    } mentionScope(emitMentionTokens);
    md_detail::AdfWalkState s;
    if (adf.is_object()) {
        md_detail::EmitAdfBlock(adf, s);
    } else if (adf.is_array()) {
        for (const auto& child : adf)
            md_detail::EmitAdfBlock(child, s);
    }
    if (outDroppedNodeTypes)
        *outDroppedNodeTypes = std::move(s.dropped);
    if (outLostFormatting) {
        outLostFormatting->clear();
        md_detail::CollectLostAdfFormatting(adf, *outLostFormatting);
    }

    // Trim trailing whitespace — most blocks emit "\n\n" suffix.
    std::string out = s.out.str();
    while (!out.empty() && (out.back() == '\n' || out.back() == ' '))
        out.pop_back();
    return out;
}

std::string MarkdownToHtml(const std::string& md) {
    md_detail::HtmlBuilder builder;

    MD_PARSER parser{};
    parser.abi_version = 0;
    parser.flags = Md4cParserFlags();
    parser.enter_block = md_detail::HtmlEnterBlock;
    parser.leave_block = md_detail::HtmlLeaveBlock;
    parser.enter_span = md_detail::SpanOutsideImageDescription<md_detail::HtmlBuilder, md_detail::HtmlEnterSpan>;
    parser.leave_span = md_detail::SpanOutsideImageDescription<md_detail::HtmlBuilder, md_detail::HtmlLeaveSpan>;
    parser.text = md_detail::HtmlTextCallback;
    parser.debug_log = Md4cDebugLogShim;
    parser.syntax = nullptr;

    md_parse(md.data(), static_cast<MD_SIZE>(md.size()), &parser, &builder);
    return builder.out.str();
}

std::string HtmlSubsetToMarkdown(const std::string& html, bool* outFellBack,
                                 std::vector<std::string>* outLostFormatting) {
    return md_detail::HtmlToMarkdown(html, outFellBack, outLostFormatting);
}

bool IsRawHtml(const std::string& text) {
    const std::size_t first = text.find_first_not_of(" \t\n\v\f\r");
    return first != std::string::npos && text[first] == '<' && text.find("</", first) != std::string::npos;
}

std::string AsRawHtml(const std::string& html) {
    const bool blank = html.find_first_not_of(" \t\n\v\f\r") == std::string::npos;
    return blank || IsRawHtml(html) ? html : "<div>" + html + "</div>";
}

std::string RewriteMentionTokens(const std::string& md,
                                 const std::function<void(const std::string& plainName, const std::string& id,
                                                          char next, std::string& out)>& write) {
    return smatchet::ui::mention::RewriteMentionTokens(md, write);
}

} // namespace MarkdownConvert
