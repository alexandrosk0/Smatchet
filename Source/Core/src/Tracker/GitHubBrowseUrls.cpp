// The web addresses of GitHubClient: an issue's page, a view's search page, and the query that names one issue.
// Nothing here makes a request.

#include "GitHubClient.h"

#include "ConfigManager.h"
#include "GitHubClientHelpers.h"
#include "GitHubQueryFromJql.h"
#include "Tracker/NamedIssueView.h"
#include "TrackerHttpUtils.h"
#include "TrackerWebAddressPure.h"

#include <string>

using smatchet::web_address::GitHubWebHost;

std::string GitHubClient::BuildBrowseUrl(const TrackerConfig& cfg, const std::string& issueKey) const {
    // Issue #979 — base URL resolves from the live cfg like every other request.
    const std::string host = GitHubWebHost(ResolveAuth(&cfg).BaseUrl);

    // github-commit-tracker-rows — commit keys (`owner/repo@sha`) route to the
    // /commit/<sha> path. Checked first because the issue-key parser rejects the
    // `@` shape anyway.
    smatchet::github::ParsedCommitKey commitKey;
    if (smatchet::github::ParseGitHubCommitKey(issueKey, commitKey)) {
        return host + smatchet::github::BuildCommitBrowseUrlSuffix(commitKey.Owner, commitKey.Repo, commitKey.Sha);
    }

    smatchet::github::ParsedIssueKey parsed;
    if (!smatchet::github::ParseGitHubIssueKey(issueKey, parsed)) {
        return "";
    }
    // https://github.com/<owner>/<repo>/issues/<n>.
    return host + "/" + parsed.Owner + "/" + parsed.Repo + "/issues/" + std::to_string(parsed.Number);
}

std::string GitHubClient::BuildQueryBrowseUrl(const TrackerConfig& cfg, const std::string& query) const {
    const smatchet::named_view::NamedView named = smatchet::named_view::ReadNamedView("GitHub", query);
    if (named.Kind != smatchet::named_view::NamedViewKind::NotNamed) {
        // A search page cannot show a list of issues, and a key of another place would open another issue.
        const std::string place =
            smatchet::web_address::GitHubPlaceId(ResolveAuth(&cfg).BaseUrl, cfg.GitHubOwner, cfg.GitHubRepo);
        const bool readable = smatchet::named_view::CheckNamedView(named, place).IsOk();
        return readable && named.Keys.size() == 1 ? BuildBrowseUrl(cfg, named.Keys.front()) : std::string();
    }
    const smatchet::github::JqlToGitHubResult translated =
        smatchet::github::TranslateJqlToGitHubSearch(query, cfg.GitHubOwner, cfg.GitHubRepo);
    if (!translated.Ok) {
        return std::string();
    }
    if (!translated.KeyFilter.empty()) {
        return BuildBrowseUrl(cfg, translated.KeyFilter); // GitHub's search has no key qualifier
    }
    if (query.empty() || translated.Query.empty() || !translated.IncludeIssuesOrPullRequests) {
        return std::string(); // a commits-only view has no issue search to show
    }
    // The search page lists issues and pull requests apart. A mixed view (`type:all`) opens on its issues.
    const bool pullRequestsOnly = translated.IncludePullRequests && !translated.IncludeCommits;
    return GitHubWebHost(ResolveAuth(&cfg).BaseUrl) + "/search?q=" + UrlEncode(translated.Query) +
           (pullRequestsOnly ? "&type=pullrequests" : "&type=issues");
}

std::string GitHubClient::BuildIssueKeyQuery(const std::string& issueKey) const {
    smatchet::github::ParsedIssueKey parsed; // rejects a commit row's key, which no view query can name
    return smatchet::github::ParseGitHubIssueKey(issueKey, parsed) ? "key = \"" + issueKey + "\"" : std::string();
}
