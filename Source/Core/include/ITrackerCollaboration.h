#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "SmatchetResult.h"
#include "TrackerError.h"
#include "TrackerFieldSchema.h"

struct TrackerConfig;

/**
 * One backend issue comment in a backend-agnostic shape, so GitHub issue comments,
 * Jira ADF comments, and Plane comments can be surfaced through a single type (see
 * `ITrackerCollaboration::FetchIssueComments`). Always opaque to UI — UI never renders
 * rich formatting from `Body`; it's plain text.
 *
 * `Id` is `std::string` to fit GitHub's int64 issue-comment id and Jira's stringly-typed
 * `1234`-style id without a discriminator field. Time fields are unix epoch seconds so
 * consumers can sort by integer comparison rather than parsing formatted strings.
 */
struct TrackerIssueComment {
    std::string Id;                // backend-stable comment id
    std::string Author;            // username / handle (GitHub user.login, Jira author.displayName)
    std::string Body;              // comment body as Markdown (GitHub native; Jira ADF / Plane HTML converted)
    std::int64_t CreatedAtSec = 0; // unix epoch seconds
    std::int64_t UpdatedAtSec = 0; // unix epoch seconds (== CreatedAtSec if never edited)
    bool BodyHasHtml = false;      // tags and HTML comments in Body are markup (GitHub), not text the author typed
};

/// Multi-out payload for `FetchIssueVotes` — replaces the old (outVoters, int* outVoteCount,
/// bool* outHasVoted, bool* outVotersInResponse) out-param soup with a single Ok value.
struct TrackerIssueVotes {
    std::vector<TrackerUser> Voters;
    int VoteCount = 0;
    bool HasVoted = false;
    bool VotersArrayInResponse = false;
};

class ITrackerCollaboration {
  public:
    virtual ~ITrackerCollaboration() = default;

    virtual TrackerError AddIssueCommentPlain(const TrackerConfig& /*cfg*/, const std::string& /*issueKey*/,
                                              const std::string& /*plainText*/) {
        return TrackerErrorInvalidRequest("AddIssueCommentPlain is not supported by this backend.");
    }

    virtual Result<std::vector<TrackerIssueComment>, TrackerError> FetchIssueComments(const std::string& /*issueKey*/) {
        return Result<std::vector<TrackerIssueComment>, TrackerError>::Err(
            TrackerErrorInvalidRequest("FetchIssueComments is not supported by this backend."));
    }

    virtual Result<std::vector<TrackerUser>, TrackerError> FetchIssueWatchers(const TrackerConfig& /*cfg*/,
                                                                              const std::string& /*issueKey*/) {
        return Result<std::vector<TrackerUser>, TrackerError>::Err(
            TrackerErrorInvalidRequest("FetchIssueWatchers is not supported by this backend."));
    }

    virtual TrackerError AddIssueWatcher(const TrackerConfig& /*cfg*/, const std::string& /*issueKey*/) {
        return TrackerErrorInvalidRequest("AddIssueWatcher is not supported by this backend.");
    }

    virtual Result<TrackerIssueVotes, TrackerError> FetchIssueVotes(const TrackerConfig& /*cfg*/,
                                                                    const std::string& /*issueKey*/) {
        return Result<TrackerIssueVotes, TrackerError>::Err(
            TrackerErrorInvalidRequest("FetchIssueVotes is not supported by this backend."));
    }

    virtual Result<std::vector<TrackerUser>, TrackerError> SearchUsersByQuery(const TrackerConfig& /*cfg*/,
                                                                              const std::string& /*query*/) {
        return Result<std::vector<TrackerUser>, TrackerError>::Err(
            TrackerErrorInvalidRequest("SearchUsersByQuery is not supported by this backend."));
    }

    /// Resolve opaque account ids to users. Complements SearchUsersByQuery, which matches
    /// display text only — an id pasted into a query or restored with a saved view has no
    /// text a search can find. Ids the backend does not know are simply absent from the
    /// result; that is not an error.
    // SMATCHET_DEVIATION(rule=duplication; reason=interface default-stub shape shared by every role interface, structural not copy-paste; owner=tracker-backend; revisit=2027-09-01)
    virtual Result<std::vector<TrackerUser>, TrackerError>
    FetchUsersByAccountIds(const TrackerConfig& /*cfg*/, const std::vector<std::string>& /*accountIds*/) {
        return Result<std::vector<TrackerUser>, TrackerError>::Err(
            TrackerErrorInvalidRequest("FetchUsersByAccountIds is not supported by this backend."));
    }

    /// True when a mention token (`[@Display Name](mention:<id>)`) in a description or comment sent through this
    /// backend becomes a real mention, and SearchUsersByQuery returns ids valid for it. Optional backend feature,
    /// so a capability flag that defaults to false (precedent: ITrackerFieldCatalog::SupportsIssueTransitions).
    virtual bool SupportsMentions() const { return false; }

    /// True when AddWorklog works; callers refuse a worklog up front otherwise, offline included.
    virtual bool SupportsWorklog() const { return false; }
    /// True when AddIssueWatcher works. A watcher list may still be unavailable (GitHub).
    virtual bool SupportsWatch() const { return false; }

    virtual TrackerError AddWorklog(const TrackerConfig& /*cfg*/, const std::string& /*issueKey*/,
                                    const std::string& /*timeSpent*/, const std::string& /*timeRemaining*/,
                                    const std::string& /*adjustEstimate*/, const std::string& /*workDescription*/,
                                    const std::string& /*startedDate*/) {
        return TrackerErrorInvalidRequest("AddWorklog is not supported by this backend.");
    }
};
