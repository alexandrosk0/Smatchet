// The issue of a direct bug report (no relay), sent to loopback servers: its own server and token create it, whatever
// the tracker settings hold (#3451). Not covered: SubmitBugReport, which accepts only https addresses and by default
// sends to the project's real relay, so no test may call it.

#include "BugReportService.h"
#include "ConfigManager.h"
#include "../support/HttpRequestCapture.h"
#include "../support/JiraCatalogHttpFixture.h"
#include "../support/TestEnvGuard.h"
#include "Tracker/IssueCreatePipeline.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace {

// A server that takes new issues for dev/reports and keeps the credentials they came with.
struct IssueServer {
    smatchet_tests::HttpRequestCapture Credentials;
    JiraCatalogHttpFixture Http; // after what its thread uses, so it stops first

    IssueServer() {
        Http.ScriptHandler(
            "/repos/dev/reports/issues",
            [this](const httplib::Request& request) {
                Credentials.Push(request.get_header_value("Authorization"));
                return nlohmann::json{{"number", 12}};
            },
            "POST");
    }
    std::string Url() { return "http://127.0.0.1:" + std::to_string(Http.Port()); }
};

} // namespace

TEST_CASE("Bug report — its own server and token create the issue (#3451)" * doctest::test_suite("[high-risk]")) {
    smatchet_tests::TestEnvGuard env;
    IssueServer reports;
    IssueServer tracker;
    TrackerConfig cfg = ConfigManager::Load();
    SUBCASE("a GitHub tracker on another server") {
        cfg.TrackerType = "GitHub";
        cfg.GitHubBaseUrl = tracker.Url();
        cfg.GitHubPat = "tracker-token";
    }
    SUBCASE("a GitHub tracker on the same server") {
        cfg.TrackerType = "GitHub";
        cfg.GitHubBaseUrl = reports.Url();
        cfg.GitHubPat = "tracker-token";
    }
    SUBCASE("no GitHub tracker") {
        cfg.TrackerType = "Jira";
        cfg.GitHubBaseUrl.clear();
        cfg.GitHubPat.clear();
    }
    ConfigManager::Save(cfg);

    smatchet::diagnostics::ResolvedBugTarget target;
    target.Ok = true;
    target.Owner = "dev";
    target.Repo = "reports";
    target.BaseUrl = reports.Url();
    target.Pat = "report-token";
    const IssueCreateResult created = smatchet::diagnostics::CreateBugReportIssue(target, "it broke", "what happened");
    CHECK(created.Ok);
    CHECK(created.IssueKey == "dev/reports#12");
    CHECK(reports.Credentials.Snapshot() == std::vector<std::string>{"Bearer report-token"});
    CHECK(tracker.Credentials.Snapshot().empty());

    target.Pat.clear(); // never the tracker's token instead
    CHECK_FALSE(smatchet::diagnostics::CreateBugReportIssue(target, "it broke", "what happened").Ok);
    CHECK(reports.Credentials.Snapshot().size() == 1);
    CHECK(tracker.Credentials.Snapshot().empty());
}
