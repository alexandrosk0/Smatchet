// Companion TU of TrackerFieldValueParser.cpp (god-file-splits convention): same public header, no API change.
// Comments + Atlassian Document Format text extraction, with the hostile-depth guards.
#include "TrackerFieldValueParser.h"
#include "TrackerFieldValueParser_detail.h"

#include "JiraCommentMappingPure.h"
#include "Logger.h"
#include "StringUtil.h"
#include "Tracker/CommentBlobFormatPure.h"

#include <nlohmann/json.hpp>

#include <sstream>
#include <string>
#include <vector>

// Atlassian Document Format is server-supplied JSON (a foreign trust boundary):
// a malicious or buggy tracker can return ADF nested thousands of levels deep,
// blowing the C++ stack via the recursive walkers below (Pillar 3 — Never crash).
// Real ADF is shallow (a handful of nesting levels); 256 sits far above any
// legitimate document while still bounding stack growth well short of overflow.
// On reaching the cap we stop recursing and degrade gracefully (truncate the
// sub-tree) rather than throw — Pillar 3 wants graceful degradation, not an
// exception unwinding through the parse.
const int kMaxAdfRecursionDepth = 256;

void WarnAdfDepthCapped() {
    static bool warned = false;
    if (!warned) {
        warned = true;
        LOG_WARN("TrackerFieldValueParser: ADF nesting exceeded depth cap (%d); truncating remainder of "
                 "document. Possible hostile or malformed tracker response.",
                 kMaxAdfRecursionDepth);
    }
}

// Bounded depth probe: true iff `v` nests deeper than `cap`. The probe's own
// recursion STOPS at `cap`, so it is bounded (ASAN-safe) even on a hostile
// arbitrarily-deep value.
bool JsonExceedsDepth(const nlohmann::json& v, int cap, int depth = 0) {
    if (depth >= cap) {
        return true;
    }
    if (v.is_object() || v.is_array()) {
        for (const auto& el : v) {
            if (JsonExceedsDepth(el, cap, depth + 1)) {
                return true;
            }
        }
    }
    return false;
}

// Serialize a SERVER-CONTROLLED value safely. nlohmann's serializer::dump
// recurses once per nesting level, so a deeply-nested hostile field or comment
// value overflows the stack — a Pillar 3 DoS, and the dump-path sibling of the ADF
// walker cap. The #1220 fix capped the walkers, but these dump fallbacks still
// recursed unbounded and crashed the ASan doctest rig. A value nested past the cap
// is therefore NOT dumped: return a bounded marker rather than recurse the serializer.
std::string SafeJsonDump(const nlohmann::json& v) {
    if (JsonExceedsDepth(v, kMaxAdfRecursionDepth)) {
        WarnAdfDepthCapped();
        return std::string("[value nesting exceeded depth cap]");
    }
    return v.dump();
}

void CollectAdfText(const nlohmann::json& node, std::vector<std::string>& out, int depth = 0) {
    if (depth >= kMaxAdfRecursionDepth) {
        WarnAdfDepthCapped();
        return;
    }
    if (!node.is_object()) {
        return;
    }

    if (node.contains("text") && node["text"].is_string()) {
        const std::string text = TrimCopy(node["text"].get<std::string>());
        if (!text.empty()) {
            out.push_back(text);
        }
    }

    if (node.contains("content") && node["content"].is_array()) {
        for (const auto& child : node["content"]) {
            CollectAdfText(child, out, depth + 1);
        }
    }
}

void ExtractAdfTextToStream(const nlohmann::json& node, std::ostringstream& out, int depth) {
    if (depth >= kMaxAdfRecursionDepth) {
        WarnAdfDepthCapped();
        return;
    }
    if (node.is_array()) {
        for (const auto& child : node) {
            ExtractAdfTextToStream(child, out, depth + 1);
        }
        return;
    }
    if (!node.is_object()) {
        return;
    }

    const std::string nodeType = JsonGetStringIfString(node, "type");

    if (nodeType == "hardBreak") {
        out << "\n";
    }

    if (node.contains("text") && node["text"].is_string()) {
        const std::string text = node["text"].get<std::string>();
        if (!text.empty()) {
            out << text;
        }
    } else if (node.contains("attrs") && node["attrs"].is_object()) {
        const auto& attrs = node["attrs"];
        if (attrs.contains("text") && attrs["text"].is_string()) {
            out << attrs["text"].get<std::string>();
        } else if (attrs.contains("title") && attrs["title"].is_string()) {
            out << attrs["title"].get<std::string>();
        } else if (attrs.contains("url") && attrs["url"].is_string()) {
            out << attrs["url"].get<std::string>();
        } else if (attrs.contains("shortName") && attrs["shortName"].is_string()) {
            out << attrs["shortName"].get<std::string>();
        }
    }

    if (node.contains("content")) {
        ExtractAdfTextToStream(node["content"], out, depth + 1);
        if (nodeType == "paragraph" || nodeType == "heading" || nodeType == "listItem") {
            out << "\n";
        }
    }
}

std::string FormatDateIfIso(const std::string& value) {
    // `value` is server-supplied (a foreign trust boundary). The size() >= 10 guard MUST
    // precede the fixed-index reads below — value[4]/value[7] on a shorter field is an
    // out-of-bounds read (Pillar 3 — Never crash). Do not weaken this to a bare index.
    if (value.size() >= 10 && value[4] == '-' && value[7] == '-') {
        return value.substr(0, 10);
    }
    return value;
}

std::string ParseCommentAuthor(const nlohmann::json& commentNode) {
    std::string author = "Unknown";
    if (commentNode.contains("author") && commentNode["author"].is_object()) {
        const auto& authorObj = commentNode["author"];
        if (authorObj.contains("displayName") && authorObj["displayName"].is_string()) {
            author = authorObj["displayName"].get<std::string>();
        }
    }
    return author;
}

std::string AdfBodyToPlainText(const nlohmann::json& body) {
    if (body.is_string()) {
        return body.get<std::string>();
    }
    if (body.is_object() && body.contains("content")) {
        std::ostringstream textStream;
        ExtractAdfTextToStream(body, textStream);
        std::string text = TrimCopy(textStream.str());
        if (text.empty()) {
            std::vector<std::string> fallbackParts;
            CollectAdfText(body, fallbackParts);
            text = JoinStrings(fallbackParts, " ");
        }
        return text;
    }
    return std::string();
}

std::string ParseComments(const nlohmann::json& commentsArray) {
    // Delegates to the ONE shared tooltip-blob pipeline: the Jira node mapper
    // (author/ADF-body/timestamp extraction) feeds the backend-agnostic
    // FormatCommentBlob, so Jira search rows, the lazy hover fetch and the
    // modal post-back all produce byte-identical fieldValues["comment"] text.
    return smatchet::tracker::FormatCommentBlob(smatchet::jira::MapJiraIssueComments(commentsArray));
}
