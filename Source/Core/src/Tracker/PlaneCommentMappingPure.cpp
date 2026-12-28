#include "PlaneCommentMappingPure.h"

#include "CommentNodeArrayPure.h"
#include "GitHubClientHelpers.h"
#include "MarkdownConvert.h"
#include "TrackerFieldValueParser.h"

#include <algorithm>
#include <cstdint>
#include <exception>

// issue-comments PR-C — pure JSON → TrackerIssueComment mapping. See header.
// Kept cpr-free / SQLite-free so the doctest rig links it without HTTP. Reuses
// the GitHub ISO-8601 parser (smatchet::github::ParseIso8601ToUnixSec) so all
// three backends share one timestamp parser.

namespace smatchet {
namespace plane {

namespace {

// Author of a Plane comment: the nested `actor_detail`, which not every server sends, else the member behind the
// `actor` or `created_by` id.
std::string CommentAuthor(const nlohmann::json& obj, const std::vector<UserDisplayLookup>& people) {
    if (!obj.is_object()) {
        return std::string();
    }
    const auto it = obj.find("actor_detail");
    if (it != obj.end() && it->is_object()) {
        const std::string display = JsonGetStringIfString(*it, "display_name");
        if (!display.empty()) {
            return display;
        }
    }
    bool hasId = false;
    for (const char* key : {"actor", "created_by"}) {
        const std::string id = JsonGetStringIfString(obj, key);
        hasId = hasId || !id.empty();
        const auto person = std::find_if(people.begin(), people.end(), [&id](const UserDisplayLookup& p) {
            return !id.empty() && p.AccountId == id;
        });
        if (person != people.end() && !person->DisplayName.empty()) {
            return person->DisplayName;
        }
    }
    return hasId ? std::string("(unknown)") : std::string();
}

// Markdown body: `comment_html` through the same HTML-subset converter the Plane description
// uses. Falls back to the plain `comment_stripped` when there is no HTML, when it holds tags
// outside the converter's allowlist (lossy conversion), when it converts to nothing, or when
// the converter throws — the mapper's never-throws contract.
std::string CommentBodyMarkdown(const nlohmann::json& obj) {
    const std::string html = JsonGetStringIfString(obj, "comment_html");
    if (!html.empty()) {
        try {
            bool fellBack = false;
            std::string md = MarkdownConvert::HtmlSubsetToMarkdown(html, &fellBack);
            while (!md.empty() && (md.back() == '\n' || md.back() == ' ')) {
                md.pop_back();
            }
            if (!fellBack && !md.empty()) {
                return md;
            }
        } catch (const std::exception&) {
            // Unconvertible HTML — the stripped plain text below still shows the words.
        }
    }
    return JsonGetStringIfString(obj, "comment_stripped");
}

} // namespace

std::vector<TrackerIssueComment> MapPlaneIssueComments(const nlohmann::json& nodesArray,
                                                       const std::vector<UserDisplayLookup>& people) {
    return smatchet::tracker::MapCommentNodeArray(nodesArray, [&people](const nlohmann::json& node) {
        TrackerIssueComment comment;
        comment.Id = JsonGetStringIfString(node, "id");
        comment.Author = CommentAuthor(node, people);
        comment.Body = CommentBodyMarkdown(node);
        smatchet::github::ParseIso8601CreatedUpdated(JsonGetStringIfString(node, "created_at"),
                                                     JsonGetStringIfString(node, "updated_at"), comment.CreatedAtSec,
                                                     comment.UpdatedAtSec);
        return comment;
    });
}

} // namespace plane
} // namespace smatchet
