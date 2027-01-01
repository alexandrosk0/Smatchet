// The text of a problem report: what is sent is what the document holds, and nothing is cut after it was shown.

#include "Diagnostics/ReportDocument.h"

#include "ConfigManager.h"
#include "Diagnostics/BugReportService.h"
#include "Diagnostics/ReportRedactor.h"
#include "TextRedaction.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <string>
#include <vector>

using namespace smatchet::diagnostics;

namespace {

ContextBundle MakeContext() {
    ContextBundle c;
    c.Env["version"] = "1.2.3";
    c.Env["build_tag"] = "abc|123";
    c.Env["os"] = "Windows";
    c.Env["arch"] = "x86_64";
    c.Env["tracker"] = "jira";
    c.Env["utc"] = "2026-05-30T12:00:00Z";
    c.LogLines = {"[INFO] started up", "[ERROR] token=supersecretvalue123 at acmecorp.atlassian.net"};
    c.AuditEvents = nlohmann::json::array({nlohmann::json{{"action", "issue_create"}, {"by", "jane@acme.example"}}});
    return c;
}

ReportRedactor Redactor() {
    TrackerConfig cfg;
    cfg.Domain = "acmecorp.atlassian.net";
    return ReportRedactor(cfg, "/home/jane/smatchet/", "/home/jane");
}

ReportDocument MakeDocument(const std::string& ownText, const ContextBundle& context = MakeContext(),
                            const ReportCrash& crash = ReportCrash()) {
    ReportDocument doc;
    doc.OwnText = ownText;
    doc.Crash = crash;
    doc.Parts = MakeReportParts(context, crash, Redactor(), kMaxReportBytes - ownText.size() - 100);
    doc.PartsState = ReportPartsState::Ready;
    return doc;
}

ReportPart& PartOf(ReportDocument& doc, ReportPartId id) {
    const auto it = std::find_if(doc.Parts.begin(), doc.Parts.end(), [id](const ReportPart& p) { return p.Id == id; });
    REQUIRE(it != doc.Parts.end());
    return *it;
}

bool Has(const std::string& text, const std::string& what) { return text.find(what) != std::string::npos; }

} // namespace

TEST_CASE("ComposeReport: the text and every part, in the order shown") {
    ReportDocument doc = MakeDocument("Grid freezes\nwhen sorting");
    const ComposedReport report = ComposeReport(doc);
    CHECK(report.Title == "[Bug] Grid freezes");
    std::size_t last = 0;
    for (const char* piece : {"### Description\n\nGrid freezes\nwhen sorting\n", "### Version and system\n\n| Field",
                              "| Version | 1.2.3 |", "| Build | abc 123 |", "| OS / Arch | Windows / x86_64 |",
                              "<summary>Recent log</summary>\n\n```text\n[INFO] started up",
                              "<summary>Recent change history</summary>\n\n```text\n"}) {
        CAPTURE(piece);
        const std::size_t at = report.Body.find(piece, last);
        REQUIRE(at != std::string::npos);
        last = at;
    }
    for (const ReportPart& part : doc.Parts) {
        CHECK(Has(report.Body, part.Text));
    }
    for (const char* secret : {"supersecret", "acmecorp", "jane"}) {
        CHECK_FALSE(Has(report.Body, secret));
    }
}

TEST_CASE("ComposeReport: what the person removed is not sent (#3173)") {
    ReportDocument doc = MakeDocument("it broke");
    PartOf(doc, ReportPartId::Log).Text = "[INFO] kept line\n";
    CHECK(Has(ComposeReport(doc).Body, "```text\n[INFO] kept line\n```"));
    CHECK_FALSE(Has(ComposeReport(doc).Body, "started up"));
    for (ReportPart& part : doc.Parts) {
        part.Text.clear();
    }
    CHECK(ComposeReport(doc).Body == "### Description\n\nit broke\n\n");
}

TEST_CASE("ComposeReport: text typed after the parts were made is sent (#3235)") {
    ReportDocument doc = MakeDocument("it broke");
    doc.OwnText += " again";
    CHECK(Has(ComposeReport(doc).Body, "it broke again\n"));
    CHECK(ComposeReport(doc).Title == "[Bug] it broke again");
}

TEST_CASE("ComposeReport: log lines stay plain text, also after an open block in the person's text") {
    ContextBundle context = MakeContext();
    context.LogLines = {"```", "</details> @someone #12 <img src=x>", "````"};
    const std::string body = ComposeReport(MakeDocument("see\n```\ncode", context)).Body;
    CHECK(Has(body, "see\n```\ncode\n```\n\n"));
    CHECK(Has(body, "\n```text\n`` `\n</details> @someone #12 <img src=x>\n`` ``\n```\n"));
}

TEST_CASE("ComposeReport: bytes that are not UTF-8 cannot break the send (#3232)") {
    ContextBundle context = MakeContext();
    context.Env["tracker"] = "j\xFCra";
    context.LogLines.push_back("C:\\Users\\J\xFCrgen\\x \xE9");
    context.AuditEvents.push_back(nlohmann::json{{"by", "J\xFCrgen"}});
    const ComposedReport report = ComposeReport(MakeDocument("caf\xE9", context));
    CHECK_NOTHROW(nlohmann::json(report.Body).dump());
    CHECK_NOTHROW(nlohmann::json(report.Title).dump());
}

TEST_CASE("MakeReportParts: a long log, history and crash keep the newest entries and say what is missing") {
    ContextBundle context = MakeContext();
    context.LogLines.clear();
    context.AuditEvents = nlohmann::json::array();
    ReportCrash crash;
    crash.Reason = "access violation";
    crash.LastActivity = "opening /home/jane/x";
    for (int i = 0; i < 5000; ++i) {
        const std::string n = std::to_string(i) + ".";
        context.LogLines.push_back(u8"log → line " + n);
        context.AuditEvents.push_back(nlohmann::json{{"n", "event " + n}});
        crash.LogTail += "crashed line " + n + "\n";
    }
    ReportDocument doc = MakeDocument("huge", context, crash);
    CHECK(ReportExcessBytes(doc) == 0);
    const ReportPart& log = PartOf(doc, ReportPartId::Log);
    CHECK(Has(log.Text, "line 4999."));
    CHECK_FALSE(Has(log.Text, "line 0."));
    CHECK(Has(log.Text, "older entries left out"));
    CHECK(log.Text.size() <= 24000);
    const ReportPart& history = PartOf(doc, ReportPartId::ChangeHistory);
    CHECK(Has(history.Text, "event 4999."));
    CHECK(Has(history.Text, "older entries left out"));
    CHECK(history.Text.size() <= 12000);
    const ReportPart& summary = PartOf(doc, ReportPartId::CrashSummary);
    CHECK(Has(summary.Text, "Crash: access violation\nLast activity: opening <home>/x\n"));
    CHECK(Has(summary.Text, "crashed line 4999."));
    CHECK(Has(summary.Text, "older entries left out"));
    CHECK(summary.Text.size() <= 12000);
}

TEST_CASE("MakeReportParts: one huge entry does not push out the others") {
    ContextBundle context = MakeContext();
    std::string huge;
    for (int i = 0; i < 20000; ++i) {
        huge += "word ";
    }
    context.LogLines = {"before", huge, "after"};
    ReportDocument doc = MakeDocument("x", context);
    const std::string& log = PartOf(doc, ReportPartId::Log).Text;
    CHECK(Has(log, "before\n"));
    CHECK(Has(log, "(shortened)\nafter\n"));
}

TEST_CASE("ReportExcessBytes: a text that fits before the parts are made still fits after") {
    for (std::size_t size = 58000; size < kMaxReportBytes; size += 50) {
        ReportDocument doc;
        doc.OwnText.assign(size, 'x');
        if (ReportExcessBytes(doc) > 0) {
            continue;
        }
        ReportCrash crash;
        crash.Reason = "r";
        crash.LastActivity.assign(3000, 'a');
        const std::size_t used = ComposeReport(doc).Body.size();
        doc.Parts = MakeReportParts(MakeContext(), crash, Redactor(), kMaxReportBytes - used);
        doc.PartsState = ReportPartsState::Ready;
        CAPTURE(size);
        REQUIRE(ReportExcessBytes(doc) == 0);
    }
}

TEST_CASE("ReportExcessBytes: the person's text is never cut; made parts give way to it") {
    ContextBundle context = MakeContext();
    context.LogLines.assign(5000, "a fairly long and repetitive log line");
    ReportDocument fits = MakeDocument(std::string(50000, 'x'), context);
    CHECK(ReportExcessBytes(fits) == 0);
    CHECK(Has(ComposeReport(fits).Body, std::string(50000, 'x')));

    fits.OwnText += std::string(20000, 'y');
    CHECK(ReportExcessBytes(fits) == ComposeReport(fits).Body.size() - kMaxReportBytes);
    CHECK(Has(ComposeReport(fits).Body, std::string(20000, 'y')));
}

TEST_CASE("MakeReportParts: no crash, no log, no history: only the version") {
    ContextBundle context;
    const std::vector<ReportPart> parts = MakeReportParts(context, ReportCrash(), Redactor(), kMaxReportBytes);
    REQUIRE(parts.size() == 1);
    CHECK(parts[0].Id == ReportPartId::Version);
}

TEST_CASE("MakeReportParts: an emulated build names the computer's own architecture") {
    const auto version = [](bool emulated, const char* host) {
        ContextBundle context = MakeContext();
        context.Env["emulated"] = emulated;
        context.Env["host_arch"] = host;
        return MakeReportParts(context, ReportCrash(), Redactor(), kMaxReportBytes).at(0).Text;
    };
    CHECK(Has(version(true, "arm64"), "| Windows / x86_64 (emulated on arm64) |"));
    CHECK(Has(version(false, "arm64"), "| Windows / x86_64 (native host arm64) |"));
    CHECK(Has(version(false, "x86_64"), "| Windows / x86_64 |"));
}

// The home folder is not one of these users', so only the shape of the path gives them away.
TEST_CASE("MakeReportParts: no part names another user's folder, whatever the name looks like") {
    for (const char* name : {"annlee", "ann.lee", "Ann Lee", "Ann Marie Lee", "Ann M. Lee", "Ann O'Lee",
                             u8"J\u00fcrgen Lee", "J\xFCrgen"}) {
        for (const char* root : {"C:/Users/", "D:/Profiles/"}) {
            CAPTURE(name);
            CAPTURE(root);
            const std::string path = std::string(root) + name + "/AppData/x/crash-1.dmp";
            ContextBundle context = MakeContext();
            context.LogLines = {"[WARN] cannot read " + path,
                                smatchet::privacy::RedactLogLine("[INFO] saved " + path)}; // as the log holds it
            context.AuditEvents[0]["path"] = path;
            ReportCrash crash;
            crash.Reason = "Access violation in " + path;
            crash.LogTail = "opening " + path;
            const ReportDocument doc = MakeDocument("it crashed", context, crash);
            REQUIRE(doc.Parts.size() == 4);
            const std::string body = ComposeReport(doc).Body;
            CHECK(Has(body, "/[user]"));
            CHECK(Has(body, "crash-1.dmp"));
            for (const char* part : {"ann.", "Ann", "annlee", "Marie", "Lee", "M.", u8"J\u00fc", "rgen"}) {
                CAPTURE(part);
                CHECK_FALSE(Has(body, part));
            }
            CHECK_NOTHROW(nlohmann::json(body).dump()); // the clients write it into a JSON request
        }
    }
}
