#include "NamedIssueView.h"

#include "GitHubClientHelpers.h"
#include "GitHubQueryFromJql.h"
#include "Json/BoundedJsonParse.h"
#include "PlaneIssueMappingPure.h"
#include "StringUtil.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace named_view {

namespace {

constexpr std::size_t kMaxNumberDigits = 10;
constexpr std::size_t kMaxProjectBytes = 64;

enum class Kind : unsigned char { None, GitHub, Linear, Plane };

Kind KindOf(const std::string& trackerType) {
    const std::string type = ToLowerAsciiCopy(TrimCopyAsciiWhitespace(trackerType));
    if (type == "github") {
        return Kind::GitHub;
    }
    return type == "linear" ? Kind::Linear : (type == "plane" ? Kind::Plane : Kind::None);
}

bool IsDigit(char c) { return c >= '0' && c <= '9'; }
/// A number as a row's id writes it: no leading zero, within bounds.
bool IsIssueNumber(const std::string& digits) {
    return !digits.empty() && digits.size() <= kMaxNumberDigits && digits[0] != '0' &&
           std::all_of(digits.begin(), digits.end(), IsDigit);
}

/// `key` is "owner/repo#n" of the repository `place` ends with.
bool IsGitHubKeyIn(const std::string& key, const std::string& place) {
    const std::size_t hash = key.find('#');
    github::ParsedIssueKey parsed;
    if (hash == std::string::npos || !IsIssueNumber(key.substr(hash + 1)) ||
        !github::ParseGitHubIssueKey(key, parsed)) {
        return false;
    }
    const std::string repository = "/" + ToLowerAsciiCopy(key.substr(0, hash));
    return EndsWithAscii(place, repository);
}

/// `key` is "PROJ-n", in upper case, as Plane and Linear write it. A Linear team key has no underscore.
bool IsProjectKey(const std::string& key, bool underscoreAllowed) {
    const std::size_t dash = key.rfind('-');
    const std::string project = plane::PlaneProjectIdentifierOfKey(key);
    return !project.empty() && project.size() <= kMaxProjectBytes && IsIssueNumber(key.substr(dash + 1)) &&
           std::all_of(project.begin(), project.end(), [underscoreAllowed](char c) {
               return IsDigit(c) || (c >= 'A' && c <= 'Z') || (c == '_' && underscoreAllowed);
           });
}

bool KeyFits(Kind kind, const std::string& key, const std::string& place) {
    if (kind == Kind::GitHub) {
        return IsGitHubKeyIn(key, place);
    }
    // The team of a Linear key is part of the place; the project of a Plane key is not.
    return IsProjectKey(key, kind == Kind::Plane) &&
           (kind != Kind::Linear || EndsWithAscii(place, "/" + ToLowerAsciiCopy(key.substr(0, key.rfind('-')))));
}

bool KeysFit(Kind kind, const std::vector<std::string>& keys, const std::string& place) {
    if (keys.empty() || keys.size() > kMaxNamedKeys || place.empty()) {
        return false;
    }
    std::vector<std::string> seen;
    for (const std::string& key : keys) {
        if (!KeyFits(kind, key, place) || HasKey(seen, key)) {
            return false;
        }
        seen.push_back(key);
    }
    return true;
}

/// Takes `text` off the front of `rest`.
bool Take(std::string& rest, const std::string& text) {
    if (rest.compare(0, text.size(), text) != 0) {
        return false;
    }
    rest.erase(0, text.size());
    return true;
}

/// Takes a quoted value off the front of `rest`.
bool TakeQuoted(std::string& rest, std::string& out) {
    if (rest.empty() || rest[0] != '"') {
        return false;
    }
    const std::size_t end = rest.find('"', 1);
    if (end == std::string::npos) {
        return false;
    }
    out = rest.substr(1, end - 1);
    rest.erase(0, end + 1);
    return true;
}

bool ReadTextForm(const std::string& query, NamedView& out) {
    std::string rest = TrimCopyAsciiWhitespace(query);
    if (!Take(rest, "key in (")) {
        return false;
    }
    do {
        std::string key;
        if (!TakeQuoted(rest, key) || out.Keys.size() >= kMaxNamedKeys) {
            return false;
        }
        out.Keys.push_back(std::move(key));
    } while (Take(rest, ","));
    return Take(rest, ") AND place = ") && TakeQuoted(rest, out.Place) && rest.empty();
}

std::string BuildPlaneQuery(const std::vector<std::string>& keys, const std::string& place, bool withProject) {
    nlohmann::json query = nlohmann::json::object();
    query["key"] = keys;
    query["place"] = place;
    if (withProject) {
        query["project_id"] = plane::PlaneProjectIdentifierOfKey(keys.front());
    }
    return query.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

/// The word `place` anywhere in a text that is no JSON. A byte that is no ASCII letter, digit or underscore ends a
/// word, so a curly quote does.
bool HasPlaceWord(const std::string& query) {
    static const std::string kWord = "place";
    const auto isWordByte = [](char c) { return IsDigit(c) || (c >= 'a' && c <= 'z') || c == '_'; };
    const std::string lower = ToLowerAsciiCopy(query);
    for (std::size_t at = lower.find(kWord); at != std::string::npos; at = lower.find(kWord, at + 1)) {
        const std::size_t end = at + kWord.size();
        if ((at == 0 || !isWordByte(lower[at - 1])) && (end == lower.size() || !isWordByte(lower[end]))) {
            return true;
        }
    }
    return false;
}

/// The Plane form. `outHasPlace` tells whether the text is about a place at all.
bool ReadJsonForm(const std::string& query, NamedView& out, bool& outHasPlace) {
    const nlohmann::json parsed = json_safe::ParseBoundedOrDiscarded(query);
    if (!parsed.is_object()) {
        // Such as a quote without an end. Other text with the word was never an object.
        outHasPlace = query.find_first_of("{}") != std::string::npos && HasPlaceWord(query);
        return false;
    }
    const auto keys = parsed.find("key");
    const auto place = parsed.find("place");
    for (auto member = parsed.begin(); member != parsed.end(); ++member) {
        outHasPlace = outHasPlace || HasPlaceWord(member.key());
    }
    if (place == parsed.end() || keys == parsed.end() || !keys->is_array() || keys->empty() ||
        keys->size() > kMaxNamedKeys || !place->is_string()) {
        return false;
    }
    for (const nlohmann::json& key : *keys) {
        if (!key.is_string()) {
            return false;
        }
        out.Keys.push_back(key.get<std::string>());
    }
    out.Place = place->get<std::string>();
    // Compared as text: the parser drops the first of two members with one name, and accepts any other member.
    const std::string text = TrimCopyAsciiWhitespace(query);
    return text == BuildPlaneQuery(out.Keys, out.Place, true) || text == BuildPlaneQuery(out.Keys, out.Place, false);
}

} // namespace

NamedView ReadNamedView(const std::string& trackerType, const std::string& query) {
    const Kind kind = KindOf(trackerType);
    NamedView view;
    bool hasPlace = false;
    bool read = false;
    if (kind == Kind::GitHub || kind == Kind::Linear) {
        // One reader for both: Linear's own translator splits at " and " and would miss a damaged condition.
        hasPlace = github::JqlHasConditionOn(query, "place");
        read = hasPlace && ReadTextForm(query, view);
    } else if (kind == Kind::Plane) {
        read = ReadJsonForm(query, view, hasPlace);
    }
    if (read && KeysFit(kind, view.Keys, view.Place)) {
        view.Kind = NamedViewKind::Named;
        return view;
    }
    NamedView refused;
    refused.Kind = hasPlace ? NamedViewKind::Malformed : NamedViewKind::NotNamed;
    return refused;
}

bool IsDamagedNamedView(const std::string& trackerType, const std::string& query) {
    return ReadNamedView(trackerType, query).Kind == NamedViewKind::Malformed;
}

std::string BuildNamedQuery(const std::string& trackerType, const std::vector<std::string>& keys,
                            const std::string& place) {
    const Kind kind = KindOf(trackerType);
    if (kind == Kind::None || keys.empty()) {
        return std::string();
    }
    if (kind != Kind::Plane) {
        return "key in (\"" + JoinStrings(keys, "\",\"") + "\") AND place = \"" + place + "\"";
    }
    return BuildPlaneQuery(keys, place, true);
}

std::size_t IndexOfKey(const std::vector<std::string>& keys, const std::string& key) {
    const auto found = std::find_if(keys.begin(), keys.end(),
                                    [&key](const std::string& named) { return EqualsIgnoreCaseAscii(named, key); });
    return static_cast<std::size_t>(std::distance(keys.begin(), found));
}

bool HasKey(const std::vector<std::string>& keys, const std::string& key) {
    return IndexOfKey(keys, key) != keys.size();
}

TrackerError CheckNamedView(const NamedView& view, const std::string& currentPlace) {
    TrackerError error;
    if (view.Kind == NamedViewKind::Malformed) {
        error = TrackerErrorInvalidRequest("This view lists fixed issues, but its query was changed. Open the links "
                                           "again to get a new view. Nothing was sent.");
    } else if (view.Kind == NamedViewKind::Named && view.Place != currentPlace) {
        error = TrackerErrorInvalidRequest("This view belongs to another server, repository, workspace or team than "
                                           "the one in Preferences > Tracker. Nothing was sent.");
    } else {
        return error;
    }
    error.RequestNotSent = true;
    return error;
}

void PublishNamedIssues(const std::vector<std::string>& keys, Result<NamedIssueRead, TrackerError> read,
                        const ITrackerIssueReader::BatchCallback& onBatch, TrackerIssueFetchSummary& summary) {
    summary.FullSyncCompleted = false;
    if (!read) {
        summary.Error = read.error();
        summary.FetchError = summary.Error.Detail.empty() ? "The issues could not be read." : summary.Error.Detail;
        return;
    }
    NamedIssueRead answer = std::move(read.value());
    std::stable_sort(answer.Rows.begin(), answer.Rows.end(), [&keys](const CachedTicket& a, const CachedTicket& b) {
        return IndexOfKey(keys, a.id) < IndexOfKey(keys, b.id);
    });
    summary.FetchedCount = answer.Rows.size();
    if (!answer.Unanswered.empty()) {
        summary.AppendWarning(
            std::to_string(answer.Unanswered.size()) + " of " + std::to_string(keys.size()) +
            " issues could not be read. They may have been moved, or this account may not read them.");
    } else if (answer.Rows.empty()) {
        // A token without access gets the same answer, so it is no proof that the issues are gone.
        summary.AppendWarning("The tracker returned none of the issues of this view.");
    }
    summary.UnansweredKeys = std::move(answer.Unanswered);
    if (!answer.Rows.empty() && onBatch) {
        onBatch(std::move(answer.Rows));
    }
}

Result<std::vector<CachedTicket>, TrackerError> RowsForMonitor(Result<NamedIssueRead, TrackerError> read) {
    using RowsResult = Result<std::vector<CachedTicket>, TrackerError>;
    if (!read) {
        return RowsResult::Err(read.error());
    }
    if (read.value().Rows.empty() && !read.value().Unanswered.empty()) {
        return RowsResult::Err(TrackerErrorUnknown("None of the issues of this view could be read."));
    }
    return RowsResult::Ok(std::move(read.value().Rows));
}

TrackerError FixedListError() {
    TrackerError error = TrackerErrorInvalidRequest("This view lists fixed issues, so no issue can leave it.");
    error.RequestNotSent = true;
    return error;
}

} // namespace named_view
} // namespace smatchet
