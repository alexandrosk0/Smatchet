#ifndef SMATCHET_GITHUB_ISSUE_HIERARCHY_H
#define SMATCHET_GITHUB_ISSUE_HIERARCHY_H

// Private header: what is read of several GitHub issues in one request: parents, sub-issues and history. A GitHub
// Enterprise server without sub-issues refuses a query that names them; that is no error here, its issues just have
// none.

#include "CachedTicketTypes.h"
#include "GitHubClientHelpers.h"
#include "SmatchetResult.h"
#include "TrackerError.h"
#include "TrackerFieldChange.h"

#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <vector>

namespace smatchet {
namespace github {

/// True when the server refused the whole query (an answer without data) because it does not know a field, a type or a
/// value in it.
bool IsUnknownFieldAnswer(const nlohmann::json& answer);

/// True when the answer has data and lists errors only about parents the user may not see. Those issues then come
/// without one.
bool OnlyParentsHidden(const nlohmann::json& answer);

struct SubIssueRows {
    std::vector<CachedTicket> Rows;
    bool Complete = true; // false when some were not read
};

/// The sub-issues of `parentKeys`, whichever repository they are in. A key that is no issue (a commit, a pull request,
/// one that is gone) has none. An error is never about single keys, so it has no kind that would make the caller look
/// for the bad one.
Result<SubIssueRows, TrackerError> FetchSubIssues(const GitHubRequestAuth& auth,
                                                  const std::vector<std::string>& parentKeys,
                                                  const std::function<bool()>& shouldCancel);

struct KeyedIssues {
    std::vector<CachedTicket> Rows;
    std::vector<std::string> Unread; // keys to look up one by one: gone, a pull request, renamed, or not answered
};

/// The issues with these keys, 100 per request, each with its parent. Only a lost connection, a rate
/// limit or a cancel is an error: one request per key would not help then.
Result<KeyedIssues, TrackerError> FetchIssuesTogether(const GitHubRequestAuth& auth,
                                                      const std::vector<std::string>& issueKeys,
                                                      const std::function<bool()>& shouldCancel);

/// The latest changes of these issues and pull requests, from their timelines. One that is gone, or a key that is no
/// issue (a commit), has none. An error is never about single keys.
Result<std::vector<TrackerFieldChange>, TrackerError> FetchFieldChanges(const GitHubRequestAuth& auth,
                                                                        const std::vector<std::string>& issueKeys,
                                                                        const std::function<bool()>& shouldCancel);

/// Adds the parent's title to rows that were looked up by key and know only its key. One that cannot be read leaves the
/// key alone, which is all the tree needs.
void AddParentTitles(const GitHubRequestAuth& auth, std::vector<CachedTicket>& rows,
                     const std::function<bool()>& shouldCancel);

/// Whether a new issue can be put under `parentKey`; asked before the issue is created, so an Err means that nothing
/// was.
TrackerError CheckNewParent(const GitHubRequestAuth& auth, const std::string& parentKey);

/// Puts a new issue, given as GitHub's answer to its creation, under `parentKey`. Sent once.
TrackerError AddSubIssue(const GitHubRequestAuth& auth, const std::string& parentKey, const nlohmann::json& created);

/// The error of a create whose issue `key` exists but could not be put under `parentKey`: says so, and is never one
/// that lets the draft be sent again.
TrackerError NotLinkedError(TrackerError cause, const std::string& key, const std::string& parentKey);

} // namespace github
} // namespace smatchet

#endif // SMATCHET_GITHUB_ISSUE_HIERARCHY_H
