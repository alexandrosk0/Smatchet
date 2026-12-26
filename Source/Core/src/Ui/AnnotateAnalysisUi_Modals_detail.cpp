#include "AnnotateAnalysisUi_Modals_detail.h"

#include "ConfigManager.h"
#include "P4Annotate.h"
#include "StringUtil.h"
#include "Tracker/TrackerFieldSchema.h"
#include "Tracker/UuidPure.h"

#include <algorithm>
#include <sstream>
#include <utility>

namespace AnnotateUiPure {

namespace {

// True when the local part of `user`'s email equals `lowerP4User` (already lower-cased), ignoring case.
bool EmailLocalPartIs(const TrackerUser& user, const std::string& lowerP4User) {
    const std::size_t at = user.EmailAddress.find('@');
    const std::string local = at == std::string::npos ? user.EmailAddress : user.EmailAddress.substr(0, at);
    return !local.empty() && ToLowerAsciiCopy(local) == lowerP4User;
}

} // namespace

std::string CsvEscape(const std::string& s) { return CsvEscapeField(GuardSpreadsheetFormula(s)); }

std::string NormalizeDateDisplay(const std::string& raw) {
    if (raw.size() >= 10 && raw[4] == '-' && raw[7] == '-') {
        return raw.substr(0, 4) + "/" + raw.substr(5, 2) + "/" + raw.substr(8, 2);
    }
    return raw;
}

std::string SanitizeTsvCell(const std::string& s) { return TsvCopyCell(s); }

std::string ReplaceStringPlaceholder(std::string str, const std::string& placeholder, const std::string& replacement) {
    size_t pos = 0;
    while ((pos = str.find(placeholder, pos)) != std::string::npos) {
        str.replace(pos, placeholder.length(), replacement);
        pos += replacement.length();
    }
    return str;
}

std::string BuildQuickCommentText(const std::string& issueKey, const std::string& templateId,
                                  const AnnotateRowView& row, const std::vector<CommentTemplate>& templates) {
    std::string text;
    bool found = false;
    auto it =
        std::find_if(templates.begin(), templates.end(), [&templateId](const auto& t) { return t.Id == templateId; });
    if (it != templates.end()) {
        text = it->Text;
        found = true;
    }
    if (!found) {
        if (templateId == "need_repro") {
            text = "Need repro details for {key} (annotate context: {path}:{line}, CL {cl}).";
        } else if (templateId == "need_logs") {
            text =
                "Please attach logs/diagnostics for {key} to continue triage.\nReference: {function} @ {path}:{line}.";
        } else {
            text = "Triage handoff for {key}:\n- Suggested owner: {user}\n- Suspect location: {function} "
                   "({path}:{line})\n- CL: {cl}";
        }
    }

    text = ReplaceStringPlaceholder(std::move(text), "{key}", issueKey);
    text = ReplaceStringPlaceholder(std::move(text), "{issueKey}", issueKey);
    text = ReplaceStringPlaceholder(std::move(text), "{path}", row.Path);
    text = ReplaceStringPlaceholder(std::move(text), "{line}", std::to_string(row.Line));
    text = ReplaceStringPlaceholder(std::move(text), "{cl}", row.Changelist);
    text = ReplaceStringPlaceholder(std::move(text), "{function}", row.Function);
    text = ReplaceStringPlaceholder(std::move(text), "{user}", row.User);

    return text;
}

std::string BuildCallstackRowTsv(const AnnotateRowView& row, std::size_t displayIndex) {
    std::ostringstream o;
    o << (displayIndex + 1) << '\t' << SanitizeTsvCell(row.Function) << '\t'
      << SanitizeTsvCell(row.Path + ':' + std::to_string(row.Line)) << '\t' << SanitizeTsvCell(row.User) << '\t'
      << SanitizeTsvCell(row.Changelist) << '\t' << SanitizeTsvCell(row.Date);
    return o.str();
}

std::string BuildAnnotatedRowTsv(const P4AnnotatedLine& ln) {
    std::ostringstream o;
    o << ln.SourceLine << '\t' << SanitizeTsvCell(ln.Changelist) << '\t' << SanitizeTsvCell(ln.User) << '\t'
      << SanitizeTsvCell(ln.Date) << '\t' << SanitizeTsvCell(ln.Code);
    return o.str();
}

bool PickJiraAccountForP4User(const std::vector<TrackerUser>& users, const std::string& p4User,
                              std::string& outAccountId, std::string& outError) {
    outAccountId.clear();
    outError.clear();
    const std::string pl = ToLowerAsciiCopy(p4User);
    for (const auto& u : users) {
        if (EmailLocalPartIs(u, pl)) {
            outAccountId = u.AccountId;
            return true;
        }
    }
    // Where the id is a user name (a GitHub login), the same name is a better guess than the first result.
    for (const auto& u : users) {
        if (!pl.empty() && ToLowerAsciiCopy(u.AccountId) == pl) {
            outAccountId = u.AccountId;
            return true;
        }
    }
    // The search of a tracker with logins (GitHub: the id is the name shown) or with plain UUIDs (Linear, Plane) also
    // matches the name people gave themselves, which anybody can set to somebody else's: no guess.
    if (!users.empty() && users.front().AccountId != users.front().DisplayName && !IsUuid(users.front().AccountId)) {
        outAccountId = users.front().AccountId;
        return true;
    }
    outError = "No tracker user match.";
    return false;
}

UserLookupOutcome ClassifyUserLookupOutcome(bool searchOk, bool liveMatch, bool trackerUnreachable, bool rosterMatch) {
    if (searchOk) {
        return liveMatch ? UserLookupOutcome::Found : UserLookupOutcome::NotFound;
    }
    if (rosterMatch) {
        return UserLookupOutcome::FoundInRoster;
    }
    return trackerUnreachable ? UserLookupOutcome::UnknownOffline : UserLookupOutcome::LookupFailed;
}

UserLookupOutcome ClassifyFoundUsers(const std::vector<TrackerUser>& users, const std::string& p4User) {
    std::string accountId;
    std::string error;
    if (PickJiraAccountForP4User(users, p4User, accountId, error)) {
        return UserLookupOutcome::Found;
    }
    return users.empty() ? UserLookupOutcome::NotFound : UserLookupOutcome::Unsure;
}

const TrackerUser* FindRosterUserForP4User(const std::vector<TrackerUser>& roster, const std::string& p4User) {
    if (p4User.empty()) {
        return nullptr;
    }
    const std::string pl = ToLowerAsciiCopy(p4User);
    for (const auto& u : roster) {
        if (EmailLocalPartIs(u, pl)) {
            return &u;
        }
    }
    for (const auto& u : roster) {
        if (!u.DisplayName.empty() && ToLowerAsciiCopy(u.DisplayName) == pl) {
            return &u;
        }
    }
    return nullptr;
}

std::string GroupLookupErrorMessage(const std::string& detail) {
    // Same fallback wording the sibling sites use (SmatchetUserInfoUi.cpp group/member fetch),
    // so an empty-Detail backend failure is still visible instead of rendering as "no groups".
    return detail.empty() ? std::string("Group lookup failed.") : detail;
}

} // namespace AnnotateUiPure
