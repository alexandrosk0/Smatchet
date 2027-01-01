// What Smatchet adds to a problem report must not name the user, the company or a folder of the computer.

#include "Diagnostics/ReportRedactor.h"

#include "ConfigManager.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <string>

using smatchet::diagnostics::ReportRedactor;

namespace {

TrackerConfig MarkedConfig() {
    TrackerConfig cfg;
    cfg.Domain = "https://acmecorp.atlassian.net";
    cfg.Email = "jane.doe@acme.example";
    JiraBackendInstance second;
    second.Domain = "jira.second.example:8443";
    second.Email = "jd2@second.example";
    cfg.JiraBackends = {second};
    cfg.PlaneUrl = "https://plane.inside.example/";
    cfg.PlaneWorkspaceSlug = "planespace";
    cfg.GitHubBaseUrl = "https://git.inside.example/api/v3";
    cfg.GitHubOwner = "octo-owner";
    cfg.LinearWorkspaceUrl = "https://linear.app/linspace";
    cfg.AiOllamaBaseUrl = "http://gpu-box.local:11434";
    return cfg;
}

ReportRedactor Marked() {
    return ReportRedactor(MarkedConfig(), "C:\\Users\\Jürgen K\\AppData\\Smatchet\\", "C:\\Users\\Jürgen K");
}

} // namespace

TEST_CASE("ReportRedactor: configured addresses and names are replaced") {
    const ReportRedactor redactor = Marked();
    for (const char* marker :
         {"acmecorp.atlassian.net", "ACMECORP.atlassian.net", "acmecorp", "jane.doe@acme.example", "Jane.Doe",
          "jane.doe%40acme.example", "jira.second.example", "jd2", "plane.inside.example", "planespace",
          "git.inside.example", "octo-owner", "linspace", "gpu-box.local", "J\xC3\xBCrgen K"}) {
        CAPTURE(marker);
        const std::string out = redactor.Redact("GET https://" + std::string(marker) + "/rest failed for " + marker);
        CHECK(out.find(marker) == std::string::npos);
        CHECK(out.find("failed for <") != std::string::npos);
    }
}

TEST_CASE("ReportRedactor: folders in each spelling, and another account's folder") {
    const ReportRedactor redactor = Marked();
    CHECK(redactor.Redact(u8"open C:\\Users\\Jürgen K\\AppData\\Smatchet\\a.db") == "open <user-data>\\a.db");
    CHECK(redactor.Redact(u8"open c:/users/Jürgen K/x.txt") == "open <home>/x.txt");
    CHECK(redactor.Redact(u8"{\"p\":\"C:\\\\Users\\\\Jürgen K\\\\x\"}") == "{\"p\":\"<home>\\\\x\"}");
    CHECK(redactor.Redact("D:\\Users\\other one\\x") == "D:\\Users\\[user]\\x");
    CHECK(redactor.Redact("read /home/other/x and '/Users/some'") == "read /home/[user]/x and '/Users/[user]'");
    // No part of a name with a space is left where nothing closes the path, also when the log redacted it before.
    CHECK(redactor.Redact(u8"cannot open C:\\Users\\Jürgen K") == "cannot open <home>");
    CHECK(redactor.Redact("cannot open C:\\Users\\[user] K") == "cannot open <home>");
    // A code page 1252 path, as an older part of Windows hands it over.
    CHECK(redactor.Redact("C:\\Users\\J\xFCrgen\\x") == "<home>\\x");
}

TEST_CASE("ReportRedactor: tokens and e-mail addresses go by their shape") {
    const std::string out =
        Marked().Redact("Authorization: Bearer abc.def\nmail someone@else.example\ntoken=supersecretvalue123");
    CHECK(out.find("abc.def") == std::string::npos);
    CHECK(out.find("someone@") == std::string::npos);
    CHECK(out.find("supersecret") == std::string::npos);
    CHECK(out.find('\n') != std::string::npos);
}

TEST_CASE("ReportRedactor: another person's address at the company's own domain") {
    for (const char* text : {"by someone@acmecorp.com done", "by someone@git.inside.example done"}) {
        CAPTURE(text);
        CHECK(Marked().Redact(text) == "by <redacted-email> done");
    }
    CHECK(Marked().RedactJsonText({{"by", "someone@acmecorp.com"}})["by"] == "<redacted-email>");
}

TEST_CASE("ReportRedactor: repositories, keys and servers in no setting") {
    TrackerConfig cfg = MarkedConfig();
    cfg.GitHubRepo = "secret-widgets";
    cfg.GitCommitRepos = "octo-owner/engine-x, other-org/tools-y";
    cfg.McpAuthToken = "short!key";
    ReportRedactor redactor(cfg, "", "");
    CHECK(redactor.Redact("octo-owner/secret-widgets#12") == "<name>/<name>#12");
    CHECK(redactor.Redact("Repo='engine-x' other-org/tools-y") == "Repo='<name>' <name>/<name>");
    CHECK(redactor.Redact("echo short!key") == "echo <redacted>");
    CHECK(redactor.Redact("GET https://old.example:8443/rest/x 404") == "GET https://<address>/rest/x 404");
    CHECK(redactor.Redact("see <https://old.example> and <https://github.com>") ==
          "see <https://<address>> and <https://github.com>");
    // Next to a known name, and as the log has it, redacted once already.
    for (const char* text : {"https://octo-owner.old.example/x", "https://engine-x-files.old.example/x",
                             "http://svc:pw@proxy.old.example:8080/x", "http://svc:<redacted>@proxy.old.example/x"}) {
        CAPTURE(text);
        const std::string out = redactor.Redact(text);
        CHECK(out.find("old.example") == std::string::npos);
        CHECK(out.find("svc") == std::string::npos);
    }
    CHECK(redactor.Redact("site oldco.atlassian.net gone") == "site <address> gone");
    CHECK(redactor.Redact("q=repo%3Aocto-owner%2Fsecret-widgets") == "q=repo%3A<name>%2F<name>");

    TrackerConfig next;
    next.Domain = "nextco.example";
    redactor.AddSettings(next);
    CHECK(redactor.Redact("to nextco.example") == "to <address>");
}

TEST_CASE("ReportRedactor: generic names do not take words out of the log") {
    TrackerConfig cfg;
    cfg.Domain = "http://jira/";
    cfg.Email = "info@x.example";
    CHECK(ReportRedactor(cfg, "", "").Redact("[INFO] JiraClient: ok") == "[INFO] JiraClient: ok");
}

TEST_CASE("ReportRedactor: ordinary words and public addresses stay") {
    TrackerConfig cfg;
    cfg.GitHubBaseUrl = "https://api.github.com";
    cfg.GitHubOwner = "ab"; // too short to tell from ordinary text
    cfg.Email = "jan@x.example";
    const ReportRedactor redactor(cfg, "/", "/root");
    const std::string line = "GET https://api.github.com/users/search ab january root 404";
    CHECK(redactor.Redact(line) == line);
    CHECK(redactor.Redact("/root/x /rootfs") == "<home>/x /rootfs");
}

TEST_CASE("ReportRedactor: change history, in values and keys, at any depth") {
    const nlohmann::json event = {{"site", "https://acmecorp.atlassian.net"},
                                  {"changes", {{{"after", "line\njane.doe"}, {"count", 3}}}},
                                  {"jane.doe@acme.example", true}};
    const nlohmann::json out = Marked().RedactJsonText(event);
    const std::string text = out.dump();
    CHECK(text.find("acmecorp") == std::string::npos);
    CHECK(text.find("jane") == std::string::npos);
    CHECK(out["changes"][0]["count"] == 3);

    nlohmann::json deep = "acmecorp";
    for (int i = 0; i < 200; ++i) {
        deep = nlohmann::json::array({deep});
    }
    CHECK(Marked().RedactJsonText(deep).dump().find("acmecorp") == std::string::npos);
}

TEST_CASE("ReportRedactor: the result is valid UTF-8") {
    CHECK_NOTHROW(nlohmann::json(Marked().Redact("caf\xE9 \xFF\xC3")).dump());
}
