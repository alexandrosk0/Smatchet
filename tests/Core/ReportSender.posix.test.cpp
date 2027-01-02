// Sending a problem report over loopback, through the relay and straight to GitHub: every way it can fail comes back as
// a result that says whether the issue may exist, and a refused report leaves no uploaded picture behind.

#include "BackendAuditTrail.h"
#include "ConfigManager.h"
#include "Diagnostics/BugReportService.h"
#include "Diagnostics/ReportSender.h"
#include "Logger.h"
#include "../support/HttpRequestCapture.h"
#include "../support/JiraCatalogHttpFixture.h"
#include "../support/NullAppMeta.h"
#include "../support/TestEnvGuard.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace smatchet::diagnostics;

namespace {

struct Server {
    smatchet_tests::HttpRequestCapture Requests; // "<METHOD> <path>\n<body>"
    JiraCatalogHttpFixture Http;                 // after what its thread uses, so it stops first

    Server() {
        Http.SetRequestObserver(
            [this](const httplib::Request& r) { Requests.Push(r.method + " " + r.path + "\n" + r.body); });
    }
    std::string Url() { return "http://127.0.0.1:" + std::to_string(Http.Port()); }
    int Count(const std::string& start) {
        int n = 0;
        for (const std::string& request : Requests.Snapshot()) {
            n += request.compare(0, start.size(), start) == 0 ? 1 : 0;
        }
        return n;
    }
    nlohmann::json LastBody() {
        const std::string last = Requests.Snapshot().back();
        return nlohmann::json::parse(last.substr(last.find('\n') + 1));
    }
};

ComposedReport Report() {
    ComposedReport r;
    r.Title = "[Bug] it broke";
    r.Body = "what happened";
    return r;
}

ResolvedBugTarget Relay(const std::string& url) {
    ResolvedBugTarget t;
    t.Ok = true;
    t.UseRelay = true;
    t.RelayUrl = url;
    return t;
}

ResolvedBugTarget Direct(const std::string& url) {
    ResolvedBugTarget t;
    t.Ok = true;
    t.BaseUrl = url;
    t.Owner = t.AssetsOwner = "dev";
    t.Repo = t.AssetsRepo = "reports";
    t.Pat = "report-token";
    return t;
}

ReportFiles Screenshot() {
    ReportFiles files;
    files.ScreenshotPath = ConfigManager::GetUserDataDirectory() + "shot.png";
    files.ScreenshotRedacted = true;
    std::ofstream(files.ScreenshotPath, std::ios::binary) << "png";
    return files;
}

const char* const kIssues = "/repos/dev/reports/issues";

void ScriptUploads(Server& server) {
    server.Http.ScriptJson("/repos/dev/reports/git/ref/heads/bug-report-assets", nlohmann::json::object());
    server.Http.SetFallbackHandler([](const httplib::Request& r) {
        return r.method == "PUT" ? nlohmann::json{{"content",
                                                   {{"html_url", "https://gh/x.png"},
                                                    {"download_url", "https://raw/x.png?token=secret"},
                                                    {"sha", "s1"}}}}
                                 : nlohmann::json::object();
    });
}

} // namespace

TEST_CASE("Report over the relay: the text arrives as composed") {
    smatchet_tests::TestEnvGuard env;
    Server server;
    server.Http.ScriptJson("/", {{"ok", true}, {"issueKey", "a/b#7"}, {"url", "https://github.com/a/b/issues/7"}},
                           "POST");
    const SubmitResult r = SendReport(Relay(server.Url() + "/"), Report(), Screenshot());
    CHECK(r.Ok);
    CHECK(r.IssueKey == "a/b#7");
    CHECK_FALSE(r.MayHaveArrived);
    const nlohmann::json sent = server.LastBody();
    CHECK(sent["title"] == "[Bug] it broke");
    CHECK(sent["body"] == "what happened");
    CHECK(sent["screenshotBase64"] == "cG5n");
}

TEST_CASE("Report: with a picture that was not drawn redacted, nothing is sent") {
    smatchet_tests::TestEnvGuard env;
    Server server;
    ScriptUploads(server);
    server.Http.ScriptJson("/", {{"ok", true}, {"issueKey", "a/b#7"}}, "POST");
    server.Http.ScriptJson(kIssues, {{"number", 12}}, "POST");
    ReportFiles files = Screenshot();
    files.ScreenshotRedacted = ReportFiles().ScreenshotRedacted; // what a caller gets that does not say
    for (const ResolvedBugTarget& target : {Relay(server.Url() + "/"), Direct(server.Url())}) {
        CAPTURE(target.UseRelay);
        const SubmitResult r = SendReport(target, Report(), files);
        CHECK_FALSE(r.Ok);
        CHECK_FALSE(r.Error.empty());
        CHECK_FALSE(r.MayHaveArrived);
    }
    CHECK(server.Requests.Snapshot().empty());
}

TEST_CASE("Report over the relay: a failure says whether the issue may exist") {
    smatchet_tests::TestEnvGuard env;
    Server server;
    bool mayExist = true;
    SUBCASE("refused") {
        server.Http.ScriptRaw("/", 400, "{\"ok\":false,\"error\":\"title required\"}", "application/json", "POST");
        mayExist = false;
    }
    SUBCASE("too many reports") {
        server.Http.ScriptStatus("/", 429, "POST");
        mayExist = false;
    }
    SUBCASE("server error") { server.Http.ScriptStatus("/", 502, "POST"); }
    SUBCASE("broken answer") { server.Http.ScriptRaw("/", 200, "<html>", "text/html", "POST"); }
    SUBCASE("answer of another shape") { server.Http.ScriptRaw("/", 200, "[1]", "application/json", "POST"); }
    SUBCASE("no issue key") { server.Http.ScriptJson("/", {{"ok", true}}, "POST"); }
    SUBCASE("answer cut off") { server.Http.ScriptCutOff("/", 200, "{\"ok\":", "POST"); }
    const SubmitResult r = SendReport(Relay(server.Url() + "/"), Report(), ReportFiles());
    CHECK_FALSE(r.Ok);
    CHECK_FALSE(r.Error.empty());
    CHECK(r.MayHaveArrived == mayExist);
    CHECK(server.Count("POST /") == 1);
}

TEST_CASE("Report over the relay: offline is a certain failure") {
    smatchet_tests::TestEnvGuard env;
    std::string url;
    {
        Server gone;
        url = gone.Url() + "/";
    }
    const SubmitResult r = SendReport(Relay(url), Report(), ReportFiles());
    CHECK_FALSE(r.Ok);
    CHECK_FALSE(r.MayHaveArrived);
}

TEST_CASE("Direct report: the picture is linked, and stays after a success") {
    smatchet_tests::TestEnvGuard env;
    Server server;
    ScriptUploads(server);
    server.Http.ScriptJson(kIssues, {{"number", 12}}, "POST");
    const SubmitResult r = SendReport(Direct(server.Url()), Report(), Screenshot());
    CHECK(r.Ok);
    CHECK(r.IssueKey == "dev/reports#12");
    CHECK(server.LastBody()["body"] == "what happened\n\n![screenshot](https://gh/x.png?raw=true)");
    CHECK(server.Count("DELETE") == 0);
}

TEST_CASE("Direct report: a refused issue takes its picture with it") {
    smatchet_tests::TestEnvGuard env;
    Server server;
    ScriptUploads(server);
    server.Http.ScriptStatus(kIssues, 422, "POST");
    const SubmitResult r = SendReport(Direct(server.Url()), Report(), Screenshot());
    CHECK_FALSE(r.Ok);
    CHECK_FALSE(r.MayHaveArrived);
    CHECK(server.Count("DELETE /repos/dev/reports/contents/bug-assets/") == 1);
    CHECK(server.LastBody()["sha"] == "s1");
    CHECK(server.LastBody()["branch"] == "bug-report-assets");
    CHECK(r.Error.find("https://gh/x.png") == std::string::npos);
    CHECK(r.Error.find("stays in the history") != std::string::npos);
}

TEST_CASE("Direct report: a picture that cannot be removed is named") {
    smatchet_tests::TestEnvGuard env;
    Server server;
    ScriptUploads(server);
    server.Http.ScriptStatus(kIssues, 422, "POST");
    server.Http.SetRequestObserver([&server](const httplib::Request& r) {
        if (r.method == "PUT") {
            server.Http.ScriptStatus(r.path, 403, "DELETE");
        }
    });
    const SubmitResult r = SendReport(Direct(server.Url()), Report(), Screenshot());
    CHECK_FALSE(r.Ok);
    CHECK(r.Error.find("https://gh/x.png") != std::string::npos);
}

TEST_CASE("Direct report: a picture whose upload answer was useless is still found and removed") {
    smatchet_tests::TestEnvGuard env;
    Server server;
    server.Http.ScriptJson("/repos/dev/reports/git/ref/heads/bug-report-assets", nlohmann::json::object());
    server.Http.SetFallbackHandler([](const httplib::Request& r) {
        return r.method == "GET" ? nlohmann::json{{"html_url", "https://gh/x.png"}, {"sha", "s2"}}
                                 : nlohmann::json::array();
    });
    server.Http.ScriptStatus(kIssues, 422, "POST");
    CHECK_FALSE(SendReport(Direct(server.Url()), Report(), Screenshot()).Ok);
    CHECK(server.Count("DELETE /repos/dev/reports/contents/bug-assets/") == 1);
    CHECK(server.LastBody()["sha"] == "s2");
}

TEST_CASE("Direct report: a picture that GitHub refused is not reported") {
    smatchet_tests::TestEnvGuard env;
    Server server;
    ScriptUploads(server);
    server.Http.ScriptStatus(kIssues, 422, "POST");
    int upload = 403;
    int lookup = 404;
    SUBCASE("and it is not there") {}
    SUBCASE("and the lookup is refused too") { lookup = 403; }
    SUBCASE("for a bad token") { upload = lookup = 401; }
    server.Http.SetStatusHandler([upload, lookup](const httplib::Request& r) {
        if (r.path.find("/contents/") == std::string::npos) {
            return 0;
        }
        return r.method == "PUT" ? upload : lookup;
    });
    const SubmitResult r = SendReport(Direct(server.Url()), Report(), Screenshot());
    CHECK_FALSE(r.Ok);
    CHECK(server.Count("PUT /repos/dev/reports/contents/bug-assets/") >= 1);
    CHECK(server.Count("GET /repos/dev/reports/contents/") == (upload == 401 ? 0 : 1));
    CHECK(server.Count("DELETE") == 0);
    CHECK(r.Error.find("screenshot") == std::string::npos);
}

TEST_CASE("Direct report: a picture that arrived before its second try was refused is removed") {
    smatchet_tests::TestEnvGuard env;
    Server server;
    server.Http.ScriptJson("/repos/dev/reports/git/ref/heads/bug-report-assets", nlohmann::json::object());
    server.Http.SetFallbackHandler(
        [](const httplib::Request&) { return nlohmann::json{{"html_url", "https://gh/x.png"}, {"sha", "s2"}}; });
    server.Http.ScriptStatus(kIssues, 422, "POST");
    server.Http.SetStatusHandler([](const httplib::Request& r) { return r.method == "PUT" ? 403 : 0; });
    CHECK_FALSE(SendReport(Direct(server.Url()), Report(), Screenshot()).Ok);
    CHECK(server.Count("DELETE /repos/dev/reports/contents/bug-assets/") == 1);
    CHECK(server.LastBody()["sha"] == "s2");
}

TEST_CASE("Direct report: a picture that may never have arrived is not called removed") {
    smatchet_tests::TestEnvGuard env;
    Server server;
    server.Http.ScriptJson("/repos/dev/reports/git/ref/heads/bug-report-assets", nlohmann::json::object());
    server.Http.ScriptStatus(kIssues, 422, "POST");
    server.Http.SetStatusHandler([](const httplib::Request& r) {
        if (r.path.find("/contents/") == std::string::npos) {
            return 0;
        }
        return r.method == "PUT" ? 200 : r.method == "GET" ? 500 : 404;
    });
    const SubmitResult r = SendReport(Direct(server.Url()), Report(), Screenshot());
    CHECK_FALSE(r.Ok);
    CHECK(server.Count("GET /repos/dev/reports/contents/") >= 1);
    CHECK(server.Count("DELETE /repos/dev/reports/contents/") == 1);
    CHECK(r.Error.find("screenshot") == std::string::npos);
}

// The upload itself needs https, so it cannot run over loopback.
TEST_CASE("Direct report: a minidump goes to no public repository and to no address without https") {
    smatchet_tests::TestEnvGuard env;
    Server server;
    ReportFiles files;
    files.DumpPath = ConfigManager::GetUserDataDirectory() + "crash.dmp";
    std::ofstream(files.DumpPath, std::ios::binary) << "dump";
    server.Http.ScriptJson("/repos/dev/reports/releases/tags/crash-dumps",
                           {{"upload_url", server.Url() + "/upload/assets{?name,label}"}});
    server.Http.ScriptJson(kIssues, {{"number", 12}}, "POST");
    bool isPrivate = false;
    SUBCASE("public") {}
    SUBCASE("private") { isPrivate = true; }
    server.Http.ScriptJson("/repos/dev/reports", {{"private", isPrivate}});
    CHECK(SendReport(Direct(server.Url()), Report(), files).Ok);
    CHECK(server.Count("GET /repos/dev/reports/releases") == (isPrivate ? 1 : 0));
    CHECK(server.Count("POST /upload") == 0);
}

TEST_CASE("Report over the relay: an attachment that cannot be read is mentioned") {
    smatchet_tests::TestEnvGuard env;
    Server server;
    server.Http.ScriptJson("/", {{"ok", true}, {"issueKey", "a/b#7"}}, "POST");
    ReportFiles files;
    files.ScreenshotPath = ConfigManager::GetUserDataDirectory() + "missing.png";
    files.ScreenshotRedacted = true;
    CHECK(SendReport(Relay(server.Url() + "/"), Report(), files).Ok);
    CHECK(server.LastBody()["body"] == "what happened\n\n_The screenshot could not be read, so it is not attached._");
}

TEST_CASE("Direct report: after a lost answer the picture stays, because the issue may link to it") {
    smatchet_tests::TestEnvGuard env;
    Server server;
    ScriptUploads(server);
    server.Http.ScriptStatus(kIssues, 500, "POST");
    const SubmitResult r = SendReport(Direct(server.Url()), Report(), Screenshot());
    CHECK_FALSE(r.Ok);
    CHECK(r.MayHaveArrived);
    CHECK(server.Count("DELETE") == 0);
}

TEST_CASE("Report parts: none are made when the settings cannot be read") {
    smatchet_tests::TestEnvGuard env;
    smatchet_tests::NullAppMeta meta;
    REQUIRE_FALSE(GatherReportParts(meta, ReportDocument()).empty());
    // Over the read limit. Only GatherReportParts is called: the relay would be the real one with these settings.
    ghc::filesystem::resize_file(ConfigManager::GetConfigPath(), 65ull * 1024 * 1024);
    ConfigManager::InvalidateCache();
    REQUIRE(ConfigManager::Load().FromUnreadableFile);
    CHECK_THROWS(GatherReportParts(meta, ReportDocument()));
}

TEST_CASE("Report parts: a site saved for the next start is taken out too") {
    smatchet_tests::TestEnvGuard env;
    smatchet_tests::NullAppMeta meta;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.Domain = "jira.running.example";
    ConfigManager::Save(cfg);
    REQUIRE(ConfigManager::SetConfigKey("domain", "jira.next.example", ConfigManager::KeyEffect::Restart));
    REQUIRE(ConfigManager::Load().Domain == "jira.running.example");
    LOG_INFO("from jira.running.example to jira.next.example");
    std::string all;
    for (const ReportPart& part : GatherReportParts(meta, ReportDocument())) {
        all += part.Text;
    }
    CHECK(all.find("from <address> to <address>") != std::string::npos);
    CHECK(all.find("next.example") == std::string::npos);
}

TEST_CASE("SubmitBugReport: nothing is sent when the contents cannot be collected") {
    struct BrokenMeta : smatchet_tests::NullAppMeta {
        std::string GetAppVersion() const override { throw std::runtime_error("no version"); }
    };
    smatchet_tests::TestEnvGuard env;
    Server server;
    server.Http.ScriptJson("/", {{"ok", true}, {"issueKey", "a/b#7"}}, "POST");
    TrackerConfig cfg = ConfigManager::Load();
    cfg.BugReportRelayUrl = server.Url() + "/";
    ConfigManager::Save(cfg);
    REQUIRE(ConfigManager::Load().BugReportRelayUrl == server.Url() + "/"); // never the project's real relay
    ReportDocument doc;
    doc.OwnText = "it broke";
    const SubmitResult r = SubmitBugReport(BrokenMeta(), doc, ReportFiles());
    CHECK_FALSE(r.Ok);
    CHECK_FALSE(r.Error.empty());
    CHECK_FALSE(r.MayHaveArrived);
    CHECK(server.Count("POST") == 0);
}

TEST_CASE("SubmitBugReport: shown parts are sent as shown; others are gathered, redacted and valid (#3173, #3232)") {
    smatchet_tests::TestEnvGuard env;
    Server server;
    server.Http.ScriptJson("/", {{"ok", true}, {"issueKey", "a/b#7"}}, "POST");
    TrackerConfig cfg = ConfigManager::Load();
    cfg.BugReportRelayUrl = server.Url() + "/";
    cfg.Domain = "acmecorp.atlassian.net";
    ConfigManager::Save(cfg);
    REQUIRE(ConfigManager::Load().BugReportRelayUrl == server.Url() + "/"); // never the project's real relay
    LOG_INFO("marker-line at acmecorp.atlassian.net caf\xE9");
    smatchet_tests::NullAppMeta meta;
    ReportDocument doc;
    doc.OwnText = "it broke";

    CHECK(SubmitBugReport(meta, doc, ReportFiles()).Ok);
    std::string body = server.LastBody()["body"];
    CHECK(body.find("marker-line at <address>") != std::string::npos);
    CHECK(body.find("acmecorp") == std::string::npos);
    CHECK(body.find(ConfigManager::GetUserDataDirectory()) == std::string::npos);

    doc.PartsState = ReportPartsState::Ready; // the person emptied every part
    CHECK(SubmitBugReport(meta, doc, ReportFiles()).Ok);
    CHECK(server.LastBody()["body"] == "### Description\n\nit broke\n\n");

    const int before = server.Count("POST /");
    doc.OwnText.assign(kMaxReportBytes + 1, 'x');
    const SubmitResult tooLong = SubmitBugReport(meta, doc, ReportFiles());
    CHECK_FALSE(tooLong.Ok);
    CHECK_FALSE(tooLong.MayHaveArrived);
    CHECK(server.Count("POST /") == before);
}
