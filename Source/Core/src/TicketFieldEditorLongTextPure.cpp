#include "TicketFieldEditorLongTextPure.h"

#include "MarkdownConvert.h"

#include "Json/BoundedJsonParse.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <exception>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace TicketFieldEditorLongTextPure {

namespace {

// True when `rich` is a JSON object whose "type" is the string "doc" (an Atlassian document).
// The type is read with find + is_string, not value(): value() throws when the key is present with
// another type (a tracker can send {"type":5}), and no caller of ClassifyRichValue catches.
bool IsAdfDocumentJson(const std::string& rich) {
    std::string parseErr;
    const nlohmann::json parsed = smatchet::json_safe::ParseBounded(rich, parseErr);
    if (!parseErr.empty() || !parsed.is_object()) {
        return false;
    }
    const auto type = parsed.find("type");
    return type != parsed.end() && type->is_string() && type->get_ref<const std::string&>() == "doc";
}

} // namespace

LongTextRichKind ClassifyRichValue(const std::string& rich) {
    if (rich.empty())
        return LongTextRichKind::None;
    size_t i = 0;
    while (i < rich.size() && (rich[i] == ' ' || rich[i] == '\t' || rich[i] == '\n' || rich[i] == '\r'))
        ++i;
    if (i >= rich.size())
        return LongTextRichKind::None;
    if (rich[i] == '{') {
        return IsAdfDocumentJson(rich) ? LongTextRichKind::Adf : LongTextRichKind::None;
    }
    // Text may stand before the first tag: an edit of the HTML itself can put it there.
    for (std::size_t lt = rich.find('<', i); lt != std::string::npos; lt = rich.find('<', lt + 1)) {
        const char next = lt + 1 < rich.size() ? rich[lt + 1] : '\0';
        if (lt == i || next == '/' || next == '!' || (next >= 'a' && next <= 'z') || (next >= 'A' && next <= 'Z')) {
            return LongTextRichKind::Html;
        }
    }
    return LongTextRichKind::None;
}

namespace {

// The editor warns about formatting a save would remove the same way as about content it would remove.
void AppendLostFormatting(std::vector<std::string>& dropped, std::vector<std::string>&& lostFormatting) {
    dropped.insert(dropped.end(), std::make_move_iterator(lostFormatting.begin()),
                   std::make_move_iterator(lostFormatting.end()));
}

} // namespace

std::string ComputeLongTextSeed(LongTextRichKind kind, const std::string& rich, const std::string& strippedFallback,
                                std::vector<std::string>& outDroppedAdfNodeTypes, bool& outRawMode) {
    outRawMode = false;
    outDroppedAdfNodeTypes.clear();
    switch (kind) {
    case LongTextRichKind::Adf: {
        try {
            std::string parseErr;
            const nlohmann::json adf = smatchet::json_safe::ParseBounded(rich, parseErr);
            if (!parseErr.empty()) {
                return strippedFallback;
            }
            // Mention tokens on: a save converts them back to mention nodes instead of flattening them to text.
            std::vector<std::string> lostFormatting;
            std::string seed = MarkdownConvert::AdfToMarkdown(adf, &outDroppedAdfNodeTypes, /*emitMentionTokens=*/true,
                                                              &lostFormatting);
            AppendLostFormatting(outDroppedAdfNodeTypes, std::move(lostFormatting));
            return seed;
        } catch (...) {
            return strippedFallback;
        }
    }
    case LongTextRichKind::Html: {
        // The HTML is remote content: a conversion that throws shows the raw value, like one that
        // met markup it does not support.
        try {
            bool fellBack = false;
            std::vector<std::string> lostFormatting;
            std::string seed = MarkdownConvert::HtmlSubsetToMarkdown(rich, &fellBack, &lostFormatting);
            if (!fellBack) {
                AppendLostFormatting(outDroppedAdfNodeTypes, std::move(lostFormatting));
                return seed;
            }
        } catch (const std::exception&) {
            outDroppedAdfNodeTypes.clear(); // the raw value loses nothing
        }
        outRawMode = true;
        return rich;
    }
    case LongTextRichKind::None:
    default:
        return strippedFallback;
    }
}

RoundTripPreview ComputeRoundTripPreview(LongTextRichKind kind, const std::string& markdown) {
    RoundTripPreview result;
    try {
        if (kind == LongTextRichKind::Html) {
            const std::string html = MarkdownConvert::MarkdownToHtml(markdown);
            bool fellBack = false;
            result.Rendered = MarkdownConvert::HtmlSubsetToMarkdown(html, &fellBack);
            result.Lossy = fellBack;
        } else {
            // Default to ADF for None / Adf — covers Jira description and generic ADF
            // fields. New issues without a stored rich value still go through ADF.
            const nlohmann::json adf = MarkdownConvert::MarkdownToAdf(markdown);
            std::vector<std::string> dropped;
            result.Rendered = MarkdownConvert::AdfToMarkdown(adf, &dropped, /*emitMentionTokens=*/true);
            result.Lossy = !dropped.empty();
        }
    } catch (...) {
        // Converter blew up on the in-progress edit (rare; usually mid-token).
        // Fall back to the raw buffer so the preview keeps updating, but flag the failure so a
        // save on genuinely unconvertible content is gated behind acknowledgement.
        result.Rendered = markdown;
        result.Lossy = false;
        result.ConversionFailed = true;
    }
    return result;
}

std::string RichValueToTooltipMarkdown(const std::string& rich, const std::string& strippedFallback) {
    if (rich.empty()) {
        return strippedFallback;
    }
    std::vector<std::string> dropped;
    bool rawMode = false;
    const LongTextRichKind kind = ClassifyRichValue(rich);
    std::string md = ComputeLongTextSeed(kind, rich, strippedFallback, dropped, rawMode);
    if (rawMode || md.empty()) {
        return strippedFallback;
    }
    return md;
}

LongTextSeedPlan PlanSeedCopy(const std::string& seed, std::size_t bufferCapacity) {
    LongTextSeedPlan plan;
    if (bufferCapacity == 0) {
        return plan;
    }
    const std::size_t copyLen = (std::min)(seed.size(), bufferCapacity - 1);
    plan.Shown.assign(seed.data(), copyLen);
    plan.Truncated = seed.size() > copyLen;
    return plan;
}

const char* LongTextDraftFormat(bool rawHtml) { return rawHtml ? "html" : "markdown"; }

bool LongTextDraftIsRawHtml(const std::string& format, const std::string& draftBase, const std::string& seed,
                            bool seedIsRaw) {
    if (!format.empty()) {
        return format == LongTextDraftFormat(true);
    }
    if (draftBase == seed) {
        return seedIsRaw;
    }
    bool raw = false;
    // Such a draft may be Markdown that mentions a tag, so only a text that starts with one is tried as HTML.
    const std::size_t first = draftBase.find_first_not_of(" \t\r\n");
    if (first != std::string::npos && draftBase[first] == '<') {
        try {
            MarkdownConvert::HtmlSubsetToMarkdown(draftBase, &raw);
        } catch (const std::exception&) {
            raw = true; // as ComputeLongTextSeed opens it
        }
    }
    return raw;
}

bool ShouldQueueLongTextEdit(const std::string& newValue, const std::string& shownSeed) {
    return newValue != shownSeed;
}

bool ShouldConfirmLongTextDiscard(const std::string& buffer, const std::string& shownSeed, bool seedLoading) {
    return !seedLoading && ShouldQueueLongTextEdit(buffer, shownSeed);
}

LongTextSaveFidelity AssessLongTextSaveFidelity(bool rawMode, const std::vector<std::string>& droppedAdfNodeTypes,
                                                bool roundTripLossy, bool seedTruncated, bool conversionFailed) {
    LongTextSaveFidelity out;
    std::vector<std::string> reasons;
    if (conversionFailed) {
        out.RequireAck = true;
        reasons.push_back("the document could not be converted for saving (its formatting may not be preserved)");
    }
    if (seedTruncated) {
        out.RequireAck = true;
        reasons.push_back("the document exceeds the editor buffer and the text beyond it was not loaded");
    }
    if (!droppedAdfNodeTypes.empty()) {
        out.RequireAck = true;
        std::string list;
        for (std::size_t i = 0; i < droppedAdfNodeTypes.size() && i < 5; ++i) {
            if (!list.empty())
                list += ", ";
            list += droppedAdfNodeTypes[i];
        }
        if (droppedAdfNodeTypes.size() > 5)
            list += ", ...";
        reasons.push_back("constructs not in the Markdown subset will be dropped (" + list + ")");
    }
    if (roundTripLossy) {
        out.RequireAck = true;
        reasons.push_back("some formatting will change in the round-trip conversion");
    }
    if (rawMode) {
        // Raw HTML is stored verbatim (best-effort, no structured validation) — warn, never block.
        reasons.push_back("raw HTML is saved verbatim without validation");
    }
    out.LossPossible = !reasons.empty();
    for (std::size_t i = 0; i < reasons.size(); ++i) {
        if (i != 0)
            out.ToastSummary += "; ";
        out.ToastSummary += reasons[i];
    }
    return out;
}

std::string LongTextDraftScope(const std::string& backendKey, const std::string& issueId, const std::string& fieldId) {
    if (backendKey.empty()) {
        return std::string();
    }
    return backendKey + "|" + issueId + "|" + fieldId;
}

std::string LegacyLongTextDraftScope(const std::string& issueId, const std::string& fieldId) {
    return issueId + "|" + fieldId;
}

bool LegacyLongTextDraftAdoptable(const std::vector<std::string>& liveSiteKeys, const std::string& siteKey) {
    if (siteKey.empty() || liveSiteKeys.empty()) {
        return false;
    }
    return std::all_of(liveSiteKeys.begin(), liveSiteKeys.end(),
                       [&siteKey](const std::string& key) { return key == siteKey; });
}

} // namespace TicketFieldEditorLongTextPure
