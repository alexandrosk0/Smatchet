// backend-impl-coverage-recovery (debt.md, 2026-06-07) — HTTP-fixture coverage for the
// JiraClient comment/worklog write shell (JiraIssueMutation.cpp): AddIssueCommentPlain and
// AddWorklog (the Annotate-context comment is Markdown through AddIssueCommentPlain —
// AnnotateContextCommentPure.test.cpp). These cfg-explicit write paths (no
// ConfigManager::Load) drive a real JiraClient at the in-process httplib loopback
// (JiraCatalogHttpFixture) over real cpr HTTP, exercising the ADF body build, the
// BackendAuditTrail begin/result wiring on both success and failure, and the
// HTTP-status → TrackerError classification. Extends the JiraCatalogHttpFixture pattern to
// the mutation comment/worklog paths flagged in backend-impl-coverage-recovery.

#include "AuditEventWindow.h"
#include "ConfigManager.h"
#include "JiraCatalogHttpFixture.h"
#include "Persistence/FieldEditAuditSource.h"
#include "TestEnvGuard.h"
#include "Tracker/JiraClient.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace {

const char* const kCommentPath = "/rest/api/3/issue/SMT-1/comment";
const char* const kWorklogPath = "/rest/api/3/issue/SMT-1/worklog";

// Every case writes BackendAuditTrail begin/result lines; the guard gives them a private user-data dir (drained and
// removed afterwards) instead of the process working directory.
using AuditEnv = smatchet_tests::TestEnvGuard;

} // namespace

TEST_CASE_FIXTURE(AuditEnv, "JiraClient::AddIssueCommentPlain — 201 is Ok and posts to the comment endpoint") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus(kCommentPath, 201, "POST");
    JiraClient client;
    const TrackerError err = client.AddIssueCommentPlain(fx.Config(), "SMT-1", "hello world");
    CHECK(err.IsOk());
    CHECK(fx.RequestCount(kCommentPath) == 1);
}

TEST_CASE_FIXTURE(AuditEnv, "JiraClient::AddIssueCommentPlain — empty issue key is InvalidRequest, no HTTP") {
    JiraCatalogHttpFixture fx;
    JiraClient client;
    const TrackerError err = client.AddIssueCommentPlain(fx.Config(), "", "text");
    CHECK_FALSE(err.IsOk());
    CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
    CHECK(fx.RequestCount(kCommentPath) == 0);
}

TEST_CASE_FIXTURE(AuditEnv, "JiraClient::AddIssueCommentPlain — missing credentials is an auth error") {
    TrackerConfig cfg;
    cfg.TrackerType = "Jira"; // Domain + ApiToken empty.
    JiraClient client;
    const TrackerError err = client.AddIssueCommentPlain(cfg, "SMT-1", "text");
    CHECK_FALSE(err.IsOk());
    CHECK(err.Kind == TrackerErrorKind::Auth);
}

TEST_CASE_FIXTURE(AuditEnv, "JiraClient::AddIssueCommentPlain — a 400 classifies as InvalidRequest (non-retryable)") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus(kCommentPath, 400, "POST");
    JiraClient client;
    const TrackerError err = client.AddIssueCommentPlain(fx.Config(), "SMT-1", "text");
    CHECK_FALSE(err.IsOk());
    CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
    CHECK_FALSE(err.IsRetryable());
}

TEST_CASE_FIXTURE(AuditEnv, "JiraClient::AddIssueCommentPlain — a 503 classifies as ServerError (retryable)") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus(kCommentPath, 503, "POST");
    JiraClient client;
    const TrackerError err = client.AddIssueCommentPlain(fx.Config(), "SMT-1", "text");
    CHECK_FALSE(err.IsOk());
    CHECK(err.Kind == TrackerErrorKind::ServerError);
    CHECK(err.IsRetryable());
}

TEST_CASE_FIXTURE(AuditEnv, "JiraClient::AddWorklog — 201 is Ok and posts to the worklog endpoint") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus(kWorklogPath, 201, "POST");
    JiraClient client;
    const TrackerError err =
        client.AddWorklog(fx.Config(), "SMT-1", "1h", "", "auto", "did some work", "2026-06-01T09:00:00.000+0000");
    CHECK(err.IsOk());
    CHECK(fx.RequestCount(kWorklogPath) == 1);
}

TEST_CASE_FIXTURE(AuditEnv, "JiraClient::AddWorklog — the 'new' adjust-estimate branch still posts and succeeds") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus(kWorklogPath, 200, "POST");
    JiraClient client;
    // adjustEstimate=="new" with a non-empty timeRemaining appends &newEstimate to the URL.
    const TrackerError err =
        client.AddWorklog(fx.Config(), "SMT-1", "2h", "3h", "new", "", "2026-06-01T09:00:00.000+0000");
    CHECK(err.IsOk());
    CHECK(fx.RequestCount(kWorklogPath) == 1);
}

TEST_CASE_FIXTURE(AuditEnv, "JiraClient::AddWorklog — empty issue key is InvalidRequest, no HTTP") {
    JiraCatalogHttpFixture fx;
    JiraClient client;
    const TrackerError err = client.AddWorklog(fx.Config(), "", "1h", "", "", "", "2026-06-01T09:00:00.000+0000");
    CHECK_FALSE(err.IsOk());
    CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
    CHECK(fx.RequestCount(kWorklogPath) == 0);
}

TEST_CASE_FIXTURE(AuditEnv, "JiraClient::AddWorklog — a 500 classifies as ServerError (retryable)") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus(kWorklogPath, 500, "POST");
    JiraClient client;
    const TrackerError err = client.AddWorklog(fx.Config(), "SMT-1", "1h", "", "", "", "2026-06-01T09:00:00.000+0000");
    CHECK_FALSE(err.IsOk());
    CHECK(err.Kind == TrackerErrorKind::ServerError);
    CHECK(err.IsRetryable());
}

TEST_CASE_FIXTURE(AuditEnv, "JiraClient — a comment or worklog that could not connect is known to be unsent (#2930)") {
    JiraCatalogHttpFixture fx;
    TrackerConfig offline = fx.Config();
    offline.Domain = "http://127.0.0.1:1"; // nothing listens there
    JiraClient client;
    const TrackerError worklog = client.AddWorklog(offline, "SMT-1", "1h", "", "", "", "2026-06-07T09:00:00.000+0000");
    CHECK(worklog.Kind == TrackerErrorKind::Transport);
    CHECK(worklog.RequestNotSent);
    CHECK(worklog.ProvablyNotApplied());
    const TrackerError comment = client.AddIssueCommentPlain(offline, "SMT-1", "text");
    CHECK(comment.Kind == TrackerErrorKind::Transport);
    CHECK(comment.RequestNotSent);

    // A server error answer: that one may have landed.
    fx.ScriptStatus(kWorklogPath, 503, "POST");
    CHECK_FALSE(
        client.AddWorklog(fx.Config(), "SMT-1", "1h", "", "", "", "2026-06-07T09:00:00.000+0000").ProvablyNotApplied());
}

TEST_CASE_FIXTURE(AuditEnv, "Jira audit — a comment and a create each leave a pair of rows that names who asked") {
    JiraCatalogHttpFixture fx;
    TrackerConfig cfg = fx.Config();
    ConfigManager::Save(cfg); // a create reads the settings on disk
    JiraClient client;
    const std::vector<std::string> sent = {"begin jira_client mcp", "result jira_client mcp"};
    const smatchet_tests::AuditEventWindow audit;
    const FieldEditAuditSource::ScopedOverride byMcp(FieldEditAuditSource::kMcp);

    fx.ScriptStatus(kCommentPath, 201, "POST");
    CHECK(client.AddIssueCommentPlain(cfg, "SMT-1", "text").IsOk());
    CHECK(audit.Attributions("issue_add_comment") == sent);

    fx.ScriptJson("/rest/api/3/issue", nlohmann::json{{"key", "SMT-2"}}, "POST");
    CHECK(client.CreateIssue(nlohmann::json{{"project", {{"key", "SMT"}}}, {"summary", "t"}}).has_value());
    CHECK(audit.Attributions("issue_create") == sent);
}
