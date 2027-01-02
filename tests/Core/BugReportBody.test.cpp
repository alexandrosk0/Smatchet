// BugReportBody / TextRedaction / ScreenshotCensor doctests — the pure half of
// the "Log a Bug" feature. docs/plans/shipped/log-a-bug-github.md Slice 2.

#include "BugReportService.h"
#include "ScreenshotCensor.h"
#include "TextRedaction.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <string>
#include <vector>

using namespace smatchet::diagnostics;
using smatchet::privacy::RedactLogLine;
using smatchet::privacy::RedactLogText;

// --------------------------------------------------------------------------
// TextRedaction
// --------------------------------------------------------------------------

TEST_CASE("RedactLogLine — scrubs auth header / secret params / userinfo / email") {
    CHECK(RedactLogLine("Authorization: Bearer ghp_AbCdEf1234567890abcdef").find("ghp_") == std::string::npos);
    CHECK(RedactLogLine("Authorization: Bearer ghp_AbCdEf1234567890abcdef").find("<redacted>") != std::string::npos);

    const std::string url = RedactLogLine("GET https://api.example.com/x?token=supersecretvalue123&page=2");
    CHECK(url.find("supersecretvalue123") == std::string::npos);
    CHECK(url.find("page=2") != std::string::npos); // non-secret param survives

    const std::string ui = RedactLogLine("connecting to https://alice:hunter2pw@db.internal/health");
    CHECK(ui.find("hunter2pw") == std::string::npos);
    CHECK(ui.find("alice") != std::string::npos);

    CHECK(RedactLogLine("mail to bob@example.com now").find("bob@example.com") == std::string::npos);
    CHECK(RedactLogLine("mail to bob@example.com now").find("<redacted-email>") != std::string::npos);
}

TEST_CASE("RedactLogLine — preserves 40-char git SHA, redacts longer opaque tokens") {
    const std::string sha = "a94a8fe5ccb19ba61c4c0873d391e987982fbbd3"; // 40-char SHA-1
    CHECK(RedactLogLine("commit " + sha + " landed").find(sha) != std::string::npos);

    // 48-char base64-ish secret -> redacted.
    const std::string tok = "AbCdEf0123456789AbCdEf0123456789AbCdEf0123456789"; // 48 chars
    CHECK(RedactLogLine("key=" + tok).find(tok) == std::string::npos);
}

TEST_CASE("RedactLogText — applies per line, preserves newlines") {
    const std::string in = "line one bob@example.com\nline two clean\n";
    const std::string out = RedactLogText(in);
    CHECK(out.find("bob@example.com") == std::string::npos);
    CHECK(out.find("line two clean") != std::string::npos);
    // two newlines preserved
    CHECK(std::count(out.begin(), out.end(), '\n') == 2);
}

TEST_CASE("RedactLogLine — redacts a 36-char UUID token (Plane), keeps benign 36-char text") {
    const std::string uuid = "550e8400-e29b-41d4-a716-446655440000"; // 36 chars, 8-4-4-4-12
    const std::string out = RedactLogLine("plane workspace " + uuid + " synced");
    CHECK(out.find(uuid) == std::string::npos);
    CHECK(out.find("<redacted>") != std::string::npos);

    // A benign 36-char run that is NOT UUID-shaped (no 8-4-4-4-12 dash structure)
    // must survive — the pattern is shape-specific, not any 36-char string.
    const std::string benign = "abcdefghijklmnopqrstuvwxyz0123456789"; // 36 chars, no dashes
    CHECK(static_cast<int>(benign.size()) == 36);
    CHECK(RedactLogLine(benign).find(benign) != std::string::npos);
}

TEST_CASE("RedactLogLine — strips CR/LF/ANSI so server data cannot forge a log line") {
    // CR/LF would forge a second physical log line; ANSI CSI drives the terminal.
    const std::string injected = "user=bob\r\n2099-01-01 FAKE level=error forged\x1b[31m DANGER\x1b[0m";
    const std::string out = RedactLogLine(injected);
    CHECK(out.find('\r') == std::string::npos);
    CHECK(out.find('\n') == std::string::npos);
    CHECK(out.find('\x1b') == std::string::npos);
    // The visible text survives (neutralized, not dropped) but as one inert line.
    CHECK(out.find("user=bob") != std::string::npos);
    CHECK(out.find("DANGER") != std::string::npos);

    // A bare ESC and other C0 controls are stripped too (no partial-escape bypass).
    const std::string ctl = std::string("a\x1b") + "b\x07" + "c\x08" + "d";
    const std::string ctlOut = RedactLogLine(ctl);
    CHECK(ctlOut.find('\x1b') == std::string::npos);
    CHECK(ctlOut.find('\x07') == std::string::npos);
    CHECK(ctlOut.find('\x08') == std::string::npos);
}

// --------------------------------------------------------------------------
// ScreenshotCensor
// --------------------------------------------------------------------------

TEST_CASE("DownscaleToMaxDimension — shrinks longest side, updates dims, no-op when small") {
    using smatchet::imaging::DownscaleToMaxDimension;

    // 4x2 uniform (value 100), comp=1, maxDim=2 -> 2x1, averages stay 100.
    std::vector<unsigned char> a(8, 100);
    int w = 4, h = 2;
    DownscaleToMaxDimension(a, w, h, 1, 2);
    CHECK(w == 2);
    CHECK(h == 1);
    CHECK(a.size() == 2u);
    CHECK(a[0] == 100);
    CHECK(a[1] == 100);

    // Already within maxDim -> no-op.
    std::vector<unsigned char> b(12, 7); // 2x2 RGB
    int bw = 2, bh = 2;
    DownscaleToMaxDimension(b, bw, bh, 3, 64);
    CHECK(bw == 2);
    CHECK(bh == 2);
    CHECK(b.size() == 12u);

    // 1920x1009-ish aspect clamps to 1280 longest side.
    std::vector<unsigned char> big(static_cast<std::size_t>(1920) * 1009 * 3, 50);
    int gw = 1920, gh = 1009;
    DownscaleToMaxDimension(big, gw, gh, 3, 1280);
    CHECK(gw == 1280);
    CHECK(gh < 1009);
    CHECK(big.size() == static_cast<std::size_t>(gw) * gh * 3);
}

// --------------------------------------------------------------------------
// ResolveBugReportTarget
// --------------------------------------------------------------------------

static TrackerConfig MakeCfg() {
    TrackerConfig cfg;
    // Direct-mode helper: clear the seeded default relay so these cases exercise
    // the owner/repo/PAT path (relay overrides direct when its URL is set).
    cfg.BugReportRelayUrl.clear();
    cfg.BugReportRelayKey.clear();
    cfg.BugReportGitHubOwner = "acme";
    cfg.BugReportGitHubRepo = "tracker";
    return cfg;
}

TEST_CASE("ResolveBugReportTarget — env token wins, defaults assets to issue repo") {
    TrackerConfig cfg = MakeCfg();
    cfg.BugReportGitHubPat = "dedicated-pat";
    const ResolvedBugTarget t = ResolveBugReportTarget(cfg, "env-token");
    REQUIRE(t.Ok);
    CHECK(t.Owner == "acme");
    CHECK(t.Repo == "tracker");
    CHECK(t.Pat == "env-token"); // env beats the dedicated PAT
    CHECK(t.BaseUrl == "https://api.github.com");
    CHECK(t.AssetsOwner == "acme"); // defaults to issue repo
    CHECK(t.AssetsRepo == "tracker");
}

TEST_CASE("ResolveBugReportTarget — env -> dedicated BugReportGitHubPat ONLY (never tracker GitHubPat)") {
    TrackerConfig cfg = MakeCfg();
    // The tracker PAT must NOT be borrowed by the bug reporter.
    cfg.GitHubPat = "tracker-pat";
    const ResolvedBugTarget noDedicated = ResolveBugReportTarget(cfg, "");
    CHECK_FALSE(noDedicated.Ok); // tracker PAT present but unusable -> no token
    CHECK(noDedicated.Pat.empty());

    cfg.BugReportGitHubPat = "dedicated-pat";
    CHECK(ResolveBugReportTarget(cfg, "").Pat == "dedicated-pat");
    CHECK(ResolveBugReportTarget(cfg, "env-token").Pat == "env-token"); // env still wins
}

TEST_CASE("ResolveBugReportTarget — explicit assets repo parsed") {
    TrackerConfig cfg = MakeCfg();
    cfg.BugReportGitHubPat = "p";
    cfg.BugReportAssetsRepo = "assets-org/blobs";
    const ResolvedBugTarget t = ResolveBugReportTarget(cfg, "");
    REQUIRE(t.Ok);
    CHECK(t.AssetsOwner == "assets-org");
    CHECK(t.AssetsRepo == "blobs");
}

TEST_CASE("ResolveBugReportTarget — the token never goes to the tracker's own server by itself (#3452)") {
    TrackerConfig cfg = MakeCfg();
    cfg.BugReportGitHubPat = "bug-report-token";

    SUBCASE("a tracker on another server: the address has to be set") {
        for (const char* url : {"https://ghe.corp.example/api/v3", "https://api.github.com@evil.example/api/v3",
                                "https://api.github.com:x@evil.example", "https://api.github.com\\.evil.example",
                                "http://api.github.com", "https://api.github.com.evil.example"}) {
            CAPTURE(url);
            cfg.GitHubBaseUrl = url;
            const ResolvedBugTarget t = ResolveBugReportTarget(cfg, "");
            CHECK_FALSE(t.Ok);
            CHECK(t.BaseUrl.empty());
            CHECK(t.Error.find("bugreport_github_base_url") != std::string::npos);
            CHECK(t.Error.find("evil") == std::string::npos);
        }
    }
    SUBCASE("a tracker on github.com") {
        for (const char* url : {"", "  ", "https://api.github.com", " https://API.github.com/ "}) {
            CAPTURE(url);
            cfg.GitHubBaseUrl = url;
            const ResolvedBugTarget t = ResolveBugReportTarget(cfg, "");
            CHECK(t.Ok);
            CHECK(t.BaseUrl == "https://api.github.com");
        }
    }
    SUBCASE("the address that was set is used, whatever the tracker is") {
        cfg.GitHubBaseUrl = "https://ghe.corp.example/api/v3";
        for (const char* url : {"https://api.github.com", "https://ghe.other.example/api/v3"}) {
            cfg.BugReportGitHubBaseUrl = url;
            const ResolvedBugTarget t = ResolveBugReportTarget(cfg, "");
            CHECK(t.Ok);
            CHECK(t.BaseUrl == url);
        }
        cfg.BugReportGitHubBaseUrl = "https://api.github.com@evil.example/api/v3";
        CHECK_FALSE(ResolveBugReportTarget(cfg, "").Ok);
    }
}

TEST_CASE("ResolveBugReportTarget — relay mode overrides direct path, needs no PAT") {
    TrackerConfig cfg; // no owner/repo, no PAT
    cfg.BugReportRelayUrl = "https://relay.example.workers.dev/report";
    cfg.BugReportRelayKey = "shhh";
    const ResolvedBugTarget t = ResolveBugReportTarget(cfg, "");
    REQUIRE(t.Ok);
    CHECK(t.UseRelay);
    CHECK(t.RelayUrl == "https://relay.example.workers.dev/report");
    CHECK(t.RelayKey == "shhh");
    CHECK(t.Pat.empty()); // no client token needed in relay mode
}

TEST_CASE("ResolveBugReportTarget — relay wins even when direct owner/repo also set") {
    TrackerConfig cfg = MakeCfg();
    cfg.BugReportGitHubPat = "p";
    cfg.BugReportRelayUrl = "https://relay.example/report";
    const ResolvedBugTarget t = ResolveBugReportTarget(cfg, "env-token");
    REQUIRE(t.Ok);
    CHECK(t.UseRelay);
}

TEST_CASE("BuildRelayRequest — title/body/censored; screenshot only when present") {
    const nlohmann::json a = BuildRelayRequest("[Bug] x", "the body", "", false);
    CHECK(a["title"] == "[Bug] x");
    CHECK(a["body"] == "the body");
    CHECK(a["censored"] == false);
    CHECK_FALSE(a.contains("screenshotBase64"));

    const nlohmann::json b = BuildRelayRequest("t", "b", "QUJD", true);
    CHECK(b["censored"] == true);
    CHECK(b["screenshotBase64"] == "QUJD");
    CHECK_FALSE(b.contains("dumpBase64"));

    // Crash dump fields included only when present; default name applied.
    const nlohmann::json c = BuildRelayRequest("t", "b", "", false, "REVG", "");
    CHECK(c["dumpBase64"] == "REVG");
    CHECK(c["dumpName"] == "crash.dmp");
    const nlohmann::json d = BuildRelayRequest("t", "b", "", false, "REVG", "crash-123.dmp");
    CHECK(d["dumpName"] == "crash-123.dmp");
}

TEST_CASE("ResolveBugReportTarget — fresh-install default seeds the project relay (issue #989 follow-up)") {
    // A brand-new TrackerConfig (no user edits) must resolve via the bundled
    // relay so bug/crash reporting works with zero setup.
    TrackerConfig fresh;
    const ResolvedBugTarget t = ResolveBugReportTarget(fresh, "");
    REQUIRE(t.Ok);
    CHECK(t.UseRelay);
    CHECK(t.RelayUrl == SmatchetDefaults::kDefaultBugReportRelayUrl);
    CHECK(t.RelayKey == SmatchetDefaults::kDefaultBugReportRelayKey);
    CHECK(t.Pat.empty());
}

TEST_CASE("ResolveBugReportTarget — a server at <name>.ghe.com") {
    TrackerConfig cfg = MakeCfg();
    cfg.BugReportGitHubPat = "p";
    cfg.BugReportGitHubBaseUrl = "https://api.octo.ghe.com";
    const ResolvedBugTarget t = ResolveBugReportTarget(cfg, "");
    CHECK(t.Ok);
    CHECK(t.Error.empty());
    CHECK(t.BaseUrl == "https://api.octo.ghe.com");

    cfg.BugReportGitHubBaseUrl.clear();
    cfg.TrackerType = "GitHub";
    cfg.GitHubBaseUrl = "https://api.octo.ghe.com"; // the tracker's own server is never taken over
    const ResolvedBugTarget unnamed = ResolveBugReportTarget(cfg, "");
    CHECK_FALSE(unnamed.Ok);
    CHECK(unnamed.Error.find("https://api.<name>.ghe.com") != std::string::npos);
}

TEST_CASE("ResolveBugReportTarget — error paths: missing repo / no PAT / bad baseUrl") {
    TrackerConfig empty;
    empty.BugReportRelayUrl.clear(); // disable the seeded relay to reach the direct-path errors
    empty.BugReportRelayKey.clear();
    CHECK_FALSE(ResolveBugReportTarget(empty, "tok").Ok); // no owner/repo

    TrackerConfig noPat = MakeCfg();
    CHECK_FALSE(ResolveBugReportTarget(noPat, "").Ok); // no token anywhere

    TrackerConfig badUrl = MakeCfg();
    badUrl.BugReportGitHubPat = "p";
    badUrl.BugReportGitHubBaseUrl = "http://not-https.example";
    const ResolvedBugTarget t = ResolveBugReportTarget(badUrl, "");
    CHECK_FALSE(t.Ok);
    CHECK(t.Error.find("base URL") != std::string::npos);
}

TEST_CASE("ResolveBugReportTarget — the relay must be https, except on this machine") {
    TrackerConfig cfg;
    const auto resolves = [&cfg](const char* url) {
        cfg.BugReportRelayUrl = url;
        const ResolvedBugTarget t = ResolveBugReportTarget(cfg, "");
        CHECK(t.Ok == t.UseRelay);
        CHECK(t.Ok != t.RelayUrl.empty());
        CHECK(t.Ok == t.Error.empty());
        return t.Ok;
    };
    CHECK(resolves("https://relay.example.test/report"));
    CHECK(resolves("HTTPS://relay.example.test:8443/report"));
    CHECK(resolves("http://127.0.0.1:8787/report"));
    CHECK(resolves("http://localhost:8787/report"));
    CHECK_FALSE(resolves("http://relay.example.test/report"));
    CHECK_FALSE(resolves("http://127.0.0.1.example.test/report"));
    CHECK_FALSE(resolves("https://relay.example.test@other.example/report"));
    CHECK_FALSE(resolves("ftp://relay.example.test/report"));
    CHECK_FALSE(resolves("relay.example.test/report"));
    CHECK_FALSE(resolves("https://relay.example.test/report\r\nX: y"));
}

TEST_CASE("IsTrustedUploadUrl — GitHub's upload host, or the Enterprise server itself") {
    using smatchet::diagnostics::IsTrustedUploadUrl;
    const std::string cloud = "https://api.github.com";
    CHECK(IsTrustedUploadUrl(cloud, "https://uploads.github.com/repos/o/r/releases/1/assets{?name,label}"));
    CHECK_FALSE(IsTrustedUploadUrl(cloud, "http://uploads.github.com/repos/o/r/releases/1/assets"));
    CHECK_FALSE(IsTrustedUploadUrl(cloud, "https://uploads.github.com.example.test/assets"));
    CHECK_FALSE(IsTrustedUploadUrl(cloud, "https://uploads.github.com@example.test/assets"));
    CHECK_FALSE(IsTrustedUploadUrl(cloud, ""));

    const std::string enterprise = "https://github.example.test/api/v3";
    CHECK(IsTrustedUploadUrl(enterprise, "https://github.example.test/api/uploads/repos/o/r/releases/1/assets"));
    CHECK_FALSE(IsTrustedUploadUrl(enterprise, "https://uploads.github.com/repos/o/r/releases/1/assets"));
    CHECK_FALSE(IsTrustedUploadUrl(enterprise, "https://github.example.test:8443/assets"));
    CHECK_FALSE(IsTrustedUploadUrl("", ""));

    const std::string residency = "https://api.octo.ghe.com";
    CHECK(IsTrustedUploadUrl(residency, "https://uploads.octo.ghe.com/repos/o/r/releases/1/assets{?name,label}"));
    CHECK(IsTrustedUploadUrl(residency, "https://api.octo.ghe.com/repos/o/r/releases/1/assets"));
    CHECK(IsTrustedUploadUrl(residency, "https://UPLOADS.Octo.GHE.com:443/assets"));
    for (const char* upload :
         {"http://uploads.octo.ghe.com/assets", "https://uploads.other.ghe.com/assets",
          "https://uploads.github.com/assets", "https://uploads.octo.ghe.com:8443/assets",
          "https://uploads.octo.ghe.com.evil.example/assets", "https://uploads.octo.ghe.com@evil.example/assets",
          "https://uploads.ghe.com/assets", "https://uploads.octo.ghe.com\\@evil.example/assets",
          "https://uploads.octo.ghe.com./assets", "https://uploads.octo.ghe.com%2eevil.example/assets",
          "https://uploads.octo.ghe.com{.evil.example/assets"}) {
        CAPTURE(upload);
        CHECK_FALSE(IsTrustedUploadUrl(residency, upload));
    }
}

TEST_CASE("BuildBugReportBrowseUrl — the web page of the issue on each kind of server") {
    using smatchet::diagnostics::BuildBugReportBrowseUrl;
    CHECK(BuildBugReportBrowseUrl("https://api.github.com", "o/r#7") == "https://github.com/o/r/issues/7");
    CHECK(BuildBugReportBrowseUrl("https://github.example.test/api/v3", "o/r#7") ==
          "https://github.example.test/o/r/issues/7");
    CHECK(BuildBugReportBrowseUrl("https://api.octo.ghe.com", "o/r#7") == "https://octo.ghe.com/o/r/issues/7");
    CHECK(BuildBugReportBrowseUrl("https://api.github.com", "no key").empty());
}

TEST_CASE("RedactUserFolders — takes the user's name out of profile paths, keeps the rest") {
    using smatchet::privacy::RedactUserFolders;
    const char* const rows[][2] = {
        {R"(C:\Users\ann\AppData\Local\Smatchet\x.log)", R"(C:\Users\[user]\AppData\Local\Smatchet\x.log)"},
        {R"(open "c:/users/Ann Lee/Documents/a.txt": denied)", R"(open "c:/users/[user]/Documents/a.txt": denied)"},
        {R"({"dir":"C:\\Users\\ann\\AppData\\Local\\"})", R"({"dir":"C:\\Users\\[user]\\AppData\\Local\\"})"},
        {R"(\\?\C:\Users\ann)", R"(\\?\C:\Users\[user])"},
        {R"(D:\Profiles\ann.lee\AppData\Roaming\x)", R"(D:\Profiles\[user]\AppData\Roaming\x)"},
        {R"(\\files\Users\ann\AppData\Local\x)", R"(\\files\Users\[user]\AppData\Local\x)"},
        {R"(in C:\Users\ann then /tmp/x)", R"(in C:\Users\[user] then /tmp/x)"},
        {"/home/ann/.config/Smatchet/", "/home/[user]/.config/Smatchet/"},
        {"/home/ann: denied, file:///home/bob/x", "/home/[user]: denied, file:///home/[user]/x"},
        {"/Users/ann/Library/Application Support/Smatchet", "/Users/[user]/Library/Application Support/Smatchet"},
        {"/srv/people/ann/.config/Smatchet", "/srv/people/[user]/.config/Smatchet"},
        {"C:\\Users\\\xc3\x85sa\\x", "C:\\Users\\[user]\\x"},
        {R"(C:\Users\Sean O'Brien\AppData\x)", R"(C:\Users\[user]\AppData\x)"},
        {"cannot open '/home/ann'", "cannot open '/home/[user]'"},
        {R"(cannot open "C:\Users\Ann Lee")", R"(cannot open "C:\Users\[user]")"},
        {R"(D:\Profiles\ann\AppData)", R"(D:\Profiles\[user]\AppData)"},
        {R"(\\files\Users\ann\Documents)", R"(\\files\Users\[user]\Documents)"},
        {R"(\\wsl$\Ubuntu\home\ann)", R"(\\wsl$\Ubuntu\home\[user])"},
        {"/mnt/c/Users/ann/x, /var/home/ann/x", "/mnt/c/Users/[user]/x, /var/home/[user]/x"},
        {R"({"text":"first\n/home/ann/x"})", R"({"text":"first\n/home/[user]/x"})"},
        {R"('C:\Users\Ann Lee' missing)", R"('C:\Users\[user]' missing)"},
        {"vscode://file/C:/Users/ann/x", "vscode://file/C:/Users/[user]/x"},
        // A path right after a web address.
        {R"(https://x.test/a,C:\Users\ann\x)", R"(https://x.test/a,C:\Users\[user]\x)"},
        {R"((https://x.test/a)C:\Users\ann\x)", R"((https://x.test/a)C:\Users\[user]\x)"},
        {"<https://x.test/a>/home/ann/x", "<https://x.test/a>/home/[user]/x"},
        {"'https://x.test/a','/home/ann/x'", "'https://x.test/a','/home/[user]/x'"},
        {R"(https://x.test/a\n/home/ann/x)", R"(https://x.test/a\n/home/[user]/x)"},
        // Text with spaces that is too long for a name.
        {"/home/ann failed because the disk was full and nothing could be written to it any more, so see the "
         "docs/readme",
         "/home/[user] failed because the disk was full and nothing could be written to it any more, so see the "
         "docs/readme"},
        // Two paths on one line, and one name after another.
        {R"(C:\Users\a\x C:\Users\b\y)", R"(C:\Users\[user]\x C:\Users\[user]\y)"},
        // Not a profile path.
        {"GET https://api.example.com/users/ann/repos", "GET https://api.example.com/users/ann/repos"},
        {"https://example.com/home/page then /home/ann", "https://example.com/home/page then /home/[user]"},
        {R"(C:\Users\)", R"(C:\Users\)"},
        {R"(D:\data\AppDataOld\x)", R"(D:\data\AppDataOld\x)"},
        {"12 users/hour, home", "12 users/hour, home"},
        {"", ""},
    };
    for (const auto& row : rows) {
        CAPTURE(row[0]);
        const std::string once = RedactUserFolders(row[0]);
        CHECK(once == row[1]);
        CHECK(RedactUserFolders(once) == once);
    }
}

TEST_CASE("RedactUserFolders — linear on long inputs" * doctest::test_suite("[high-risk]")) {
    using smatchet::privacy::RedactUserFolders;
    const std::size_t kLen = 256 * 1024;
    const std::string slashes(kLen, '\\');
    CHECK(RedactUserFolders(slashes) == slashes);
    CHECK(RedactUserFolders("/home/" + std::string(kLen, 'a')) == "/home/[user]");
    std::string nested;
    while (nested.size() < kLen) {
        nested += "/home/ ";
    }
    CHECK(RedactUserFolders(nested).size() >= nested.size());
}

TEST_CASE("RedactLogLine — a secret after a profile folder is still removed whole" *
          doctest::test_suite("[high-risk]")) {
    for (const char* line : {"cwd /home/ann token=abZ9/cdSECRETq", "cwd /home/ann password=abZ9/cdSECRETq",
                             "in C:/Users/ann client_secret=abZ9/cdSECRETq", R"(D:\a token=abSECRETq\AppData\x)"}) {
        CAPTURE(std::string(line));
        const std::string redacted = smatchet::privacy::RedactLogLine(line);
        CHECK(redacted.find("SECRET") == std::string::npos);
        CHECK(redacted.find("ann") == std::string::npos);
    }
}

TEST_CASE("RedactLogLine — a long run around a profile folder stays hidden" * doctest::test_suite("[high-risk]")) {
    const std::string key = "AbCdEfGhIjKlMnOpQrStUvWxYz012345"; // below the long-token minimum on its own
    struct Row {
        std::string Line;
        std::string Expected;
    };
    const Row rows[] = {
        {"GET /api/v2/users/ann/keys/" + key, "GET <redacted>/users/[user]<redacted>"},
        {"GET /keys/" + key + "/users/ann/x", "GET <redacted>/users/[user]<redacted>"},
        {"https://bob:pw@h.test/users/ann/keys/" + key, "https://bob:<redacted>@h.<redacted>"},
        {"/home/ann/" + key + " end", "/home/[user]<redacted> end"},
        {"D:/Profiles/Ann Lee/AppData/" + key, "D:/Profiles/[user]<redacted>"},
        {"D:/Profiles/annlee/AppData/" + key, "D:<redacted>/[user]<redacted>"},
        {"/srv/" + key + "/ann/.config/x", "<redacted>/[user]<redacted>.config/x"},
        {"/home/a-user-with-a-long-name/keys/0123456789", "/home/[user]<redacted>"},
        // A second profile folder whose name is only partly in the run.
        {"/home/ann/backup/2026-12-30/machine-01/home/bob.smith/notes", "/home/[user]<redacted>/notes"},
        {"/home/ann/" + key + "/machine/home/Bob Smith/x", "/home/[user]<redacted>/x"},
        {"/home/ann/" + key + "/machine/Bob Smith/AppData/x", "/home/[user]<redacted>[user]/AppData/x"},
        {"/home/ann/" + key + "/machine/.bob/AppData/x", "/home/[user]<redacted>[user]/AppData/x"},
        {"/home/ann/" + key + "/home/Bob Lee/home/Cid Lee/x", "/home/[user]<redacted>/home/[user]/x"},
        {"/home/ann/" + key + "/home/Bob Lee/" + key + "/notes", "/home/[user]<redacted>"},
        {"/home/ann/short/x", "/home/[user]/short/x"},
    };
    for (const Row& row : rows) {
        CAPTURE(row.Line);
        CHECK(smatchet::privacy::RedactLogLine(row.Line) == row.Expected);
    }
}

// ---- #989 regression: a cut inside a UTF-8 sequence → GitHub 422 ----

TEST_CASE("TruncateUtf8 — never splits a multi-byte sequence") {
    // "é" = 0xC3 0xA9. Cap landing on the continuation byte must back off.
    std::string s = u8"abcé";
    smatchet::diagnostics::TruncateUtf8(s, 4); // byte 4 = 0xA9 (continuation)
    CHECK(s == "abc");

    std::string ascii = "abcdef";
    smatchet::diagnostics::TruncateUtf8(ascii, 4);
    CHECK(ascii == "abcd");

    std::string untouched = u8"aé";
    smatchet::diagnostics::TruncateUtf8(untouched, 16);
    CHECK(untouched == u8"aé");
}

TEST_CASE("BuildIssueTitle — first line, 256-char GitHub cap, UTF-8-safe (issue #989)") {
    CHECK(smatchet::diagnostics::BuildIssueTitle("") == "[Bug] Report from Smatchet");
    CHECK(smatchet::diagnostics::BuildIssueTitle("short title\nrest") == "[Bug] short title");
    // The repository may be public: the title does not name the user's folder, and is valid in a JSON request.
    CHECK(smatchet::diagnostics::BuildIssueTitle("Crash in C:\\Users\\annlee\\game\nMore") ==
          R"([Bug] Crash in C:\Users\[user]\game)");
    CHECK_NOTHROW(nlohmann::json(smatchet::diagnostics::BuildIssueTitle("C:\\Users\\J\xFCrgen\\x \xC3")).dump());

    std::string longLine(300, 'x');
    const std::string capped = smatchet::diagnostics::BuildIssueTitle(longLine + "\nbody");
    CHECK(capped.size() < 256);
    CHECK(capped.find(u8"…") != std::string::npos);

    // Multi-byte char straddling the cap must not be split: the é starts at
    // byte 199, the 200-byte cap lands on its continuation byte, so the whole
    // é is dropped — no lone 0xC3 lead byte may survive.
    std::string tricky(199, 'y');
    tricky += u8"é"; // bytes 199-200 = the 2-byte é
    const std::string safe = smatchet::diagnostics::BuildIssueTitle(tricky);
    CHECK(safe.find('\xC3') == std::string::npos);
    CHECK(safe.find(u8"…") != std::string::npos);
}

// --------------------------------------------------------------------------
// Crash-minidump privacy gates
//
// A minidump carries the crashing thread's stack memory, so two decisions keep it
// off the open internet: it uploads ONLY to a private repo, and its markdown never
// names the local path. Both live in this pure layer precisely so they can be
// pinned here without network.
// --------------------------------------------------------------------------

TEST_CASE("RepoResponseSaysPrivate — only a 200 saying private:true opens the gate") {
    CHECK(RepoResponseSaysPrivate(200, R"({"private":true})"));
    CHECK(RepoResponseSaysPrivate(200, R"({"name":"r","private":true,"fork":false})"));

    // The one shape that must never be mistaken for private.
    CHECK_FALSE(RepoResponseSaysPrivate(200, R"({"private":false})"));
}

TEST_CASE("RepoResponseSaysPrivate — every ambiguous answer fails CLOSED") {
    // Non-200: 404 is what GitHub returns for a repo the token cannot see, so it
    // must NOT be read as "probably fine".
    CHECK_FALSE(RepoResponseSaysPrivate(404, R"({"private":true})"));
    CHECK_FALSE(RepoResponseSaysPrivate(500, R"({"private":true})"));
    CHECK_FALSE(RepoResponseSaysPrivate(0, R"({"private":true})")); // transport failure

    // Unparseable / empty / truncated body.
    CHECK_FALSE(RepoResponseSaysPrivate(200, ""));
    CHECK_FALSE(RepoResponseSaysPrivate(200, "not json at all"));
    CHECK_FALSE(RepoResponseSaysPrivate(200, R"({"private":tr)"));

    // Well-formed JSON that is not an object, or lacks the key.
    CHECK_FALSE(RepoResponseSaysPrivate(200, "[]"));
    CHECK_FALSE(RepoResponseSaysPrivate(200, "null"));
    CHECK_FALSE(RepoResponseSaysPrivate(200, R"({"name":"r"})"));

    // Present but wrong-typed — a truthy-looking string or number must not pass.
    CHECK_FALSE(RepoResponseSaysPrivate(200, R"({"private":"true"})"));
    CHECK_FALSE(RepoResponseSaysPrivate(200, R"({"private":1})"));
    CHECK_FALSE(RepoResponseSaysPrivate(200, R"({"private":null})"));
}

TEST_CASE("BuildCrashDumpMarkdown — never names the local path") {
    // Upload succeeded: a plain link, no file path.
    const std::string ok = BuildCrashDumpMarkdown("crash-20260607-220001.dmp", "https://example.test/c.dmp");
    CHECK(ok == "[Crash minidump](https://example.test/c.dmp)");

    // Upload skipped/failed: names the FILE only. The absolute path runs through
    // the user's home directory, and this markdown is appended after the egress
    // preview, so the user never sees it to redact it.
    const std::string failed = BuildCrashDumpMarkdown("crash-20260607-220001.dmp", "");
    CHECK(failed.find("crash-20260607-220001.dmp") != std::string::npos);
    CHECK(failed.find("C:\\Users") == std::string::npos);
    CHECK(failed.find('/') == std::string::npos);
    CHECK(failed.find('\\') == std::string::npos);

    // Empty name still produces a body-safe note rather than empty backticks.
    CHECK(BuildCrashDumpMarkdown("", "").find("crash.dmp") != std::string::npos);
}
