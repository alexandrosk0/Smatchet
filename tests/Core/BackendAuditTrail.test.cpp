// BackendAuditTrail tests — exercise the pure-logic surface (Redact*, MakeFieldDiffUnknownBefore,
// MakeOperationId) and the file-IO append + read path against a per-test temp directory.
//
// We do NOT exercise the async writer's full lifecycle (the static AuditWriter::thread persists
// for the entire process); we rely on a short sleep + retry probe of the audit file to verify
// that AppendEvent actually flushes. Because the writer is a process-wide singleton, tests must
// not run in parallel (doctest is single-threaded by default — fine).

#include "BackendAuditTrail.h"
#include "ConfigManager.h"
#include "AuditEventWindow.h"
#include "FileIo.h"
#include "Json/BoundedJsonParse.h"
#include "Persistence/AuditLineQueuePure.h"
#include "Persistence/FieldEditAuditSource.h"
#include "TestEnvGuard.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <fstream>
#include <string>
#include <system_error>
#include <thread>

#if defined(__linux__)
#include <unistd.h>
#endif

using namespace BackendAuditTrail;

namespace {

/// Per-test scoped temp directory with ConfigManager's user-data dir pointed at it, so the audit writer routes
/// there; drained and removed on destruction. **Process-wide**: guards nest (the runtime-dir-change case holds two)
/// but never run concurrently, which doctest's single-threaded runner guarantees.
using AuditDirGuard = smatchet_tests::TestEnvGuard;

/// Wait for the async audit writer to flush at least `expected_min` lines that contain
/// `operationId` to the audit file at `path`. Operation-id filtering scopes the wait to events
/// the current test produced — useful because the AuditWriter is a process-wide singleton and
/// the audit file may accumulate lines from earlier tests in the same run.
/// Returns the number of matching lines observed (after the count is met, or timeout).
std::size_t WaitForOperationLinesAt(const std::string& path, const std::string& operationId, std::size_t expected_min,
                                    int timeout_ms = 2000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    std::size_t matches = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        std::ifstream f(path, std::ios::binary);
        if (f.is_open()) {
            matches = 0;
            std::string l;
            while (std::getline(f, l)) {
                if (l.find(operationId) != std::string::npos)
                    ++matches;
            }
            if (matches >= expected_min)
                return matches;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return matches;
}

std::size_t WaitForOperationLines(const std::string& operationId, std::size_t expected_min, int timeout_ms = 2000) {
    return WaitForOperationLinesAt(GetAuditFilePath(), operationId, expected_min, timeout_ms);
}

} // namespace

TEST_CASE("BackendAuditTrail: MakeOperationId generates unique monotonic ids") {
    const std::string a = MakeOperationId("create");
    const std::string b = MakeOperationId("create");
    CHECK_FALSE(a.empty());
    CHECK_FALSE(b.empty());
    CHECK(a != b);
    CHECK(a.find("create-") == 0);
    CHECK(b.find("create-") == 0);
}

TEST_CASE("BackendAuditTrail: MakeOperationId falls back to 'audit' for empty prefix") {
    const std::string id = MakeOperationId("");
    CHECK(id.find("audit-") == 0);
}

TEST_CASE("BackendAuditTrail: RedactText redacts sensitive keys") {
    CHECK(RedactText("password", "hunter2") == "[redacted]");
    CHECK(RedactText("api_token", "abc123") == "[redacted]");
    CHECK(RedactText("apikey", "abc") == "[redacted]");
    CHECK(RedactText("Authorization", "Bearer xyz") == "[redacted]");
    CHECK(RedactText("summary", "Public summary") == "[redacted]"); // 'summary' is on the sensitive list
    CHECK(RedactText("description", "long text") == "[redacted]");
}

TEST_CASE("BackendAuditTrail: the title of an issue is redacted for every tracker") {
    // Jira writes the fields it sent. GitHub and Linear write a diff, where a title is the field "title".
    const nlohmann::json jira = {{"fields", {{"summary", "Private plan"}, {"priority", {{"name", "High"}}}}}};
    const nlohmann::json diff = {
        {"diff", BackendAuditTrail::MakeFieldDiffUnknownBefore({{"title", "Private plan"}, {"state", "open"}})}};
    CHECK(RedactJson(jira).dump().find("Private plan") == std::string::npos);
    CHECK(RedactJson(diff).dump().find("Private plan") == std::string::npos);
    CHECK(RedactText("title", "Private plan") == "[redacted]");
    // The values that are kept on purpose stay readable.
    CHECK(RedactJson(jira).dump().find("High") != std::string::npos);
    CHECK(RedactJson(diff).dump().find("open") != std::string::npos);
}

TEST_CASE("BackendAuditTrail: RedactText passes non-sensitive keys untouched (truncated if very long)") {
    CHECK(RedactText("project", "PROJ") == "PROJ");
    CHECK(RedactText("issuetype", "Story") == "Story");
    CHECK(RedactText("status", "Open") == "Open");

    // Truncation kicks in at >1000 chars
    std::string longVal(1500, 'a');
    const std::string out = RedactText("project", longVal);
    CHECK(out.size() < longVal.size());
    CHECK(out.find("[truncated]") != std::string::npos);
}

TEST_CASE("BackendAuditTrail: RedactJson redacts sensitive object keys recursively") {
    nlohmann::json j = {
        {"project", "PROJ"},
        {"summary", "secret"},
        {"meta", {{"token", "abc"}, {"safe", "yes"}}},
    };
    const auto r = RedactJson(j);
    CHECK(r["project"].get<std::string>() == "PROJ");
    CHECK(r["summary"].get<std::string>() == "[redacted]");
    CHECK(r["meta"]["token"].get<std::string>() == "[redacted]");
    CHECK(r["meta"]["safe"].get<std::string>() == "yes");
}

TEST_CASE("BackendAuditTrail: RedactJson recognises field-diff objects and redacts before/after by field id") {
    nlohmann::json diff = nlohmann::json::array();
    diff.push_back({{"field_id", "summary"}, {"before", "old"}, {"after", "new"}});
    diff.push_back({{"field_id", "priority"}, {"before", "Low"}, {"after", "High"}});

    const auto r = RedactJson(diff);
    REQUIRE(r.is_array());
    REQUIRE(r.size() == 2);
    // 'summary' is on the sensitive key list → both before+after redacted.
    CHECK(r[0]["before"].get<std::string>() == "[redacted]");
    CHECK(r[0]["after"].get<std::string>() == "[redacted]");
    CHECK(r[0]["field_id"].get<std::string>() == "summary");

    // 'priority' is not sensitive → before+after pass through.
    CHECK(r[1]["before"].get<std::string>() == "Low");
    CHECK(r[1]["after"].get<std::string>() == "High");
}

TEST_CASE("BackendAuditTrail: MakeFieldDiffUnknownBefore builds an array of {field_id, before='unknown', after}") {
    nlohmann::json fields = {{"summary", "S"}, {"priority", "High"}};
    const auto diff = MakeFieldDiffUnknownBefore(fields);
    REQUIRE(diff.is_array());
    REQUIRE(diff.size() == 2);
    for (const auto& e : diff) {
        CHECK(e.contains("field_id"));
        CHECK(e["before"].get<std::string>() == "unknown");
        CHECK(e.contains("after"));
        CHECK(e["before_reason"].get<std::string>() == "previous value not available at mutation boundary");
    }
}

TEST_CASE("BackendAuditTrail: MakeFieldDiffUnknownBefore returns empty array for non-object input") {
    CHECK(MakeFieldDiffUnknownBefore(nlohmann::json("string")).empty());
    CHECK(MakeFieldDiffUnknownBefore(nlohmann::json::array()).empty());
    CHECK(MakeFieldDiffUnknownBefore(nlohmann::json::object()).empty());
}

// The async writer thread re-resolves GetAuditFilePath() per event, so tests that swap the
// user-data dir between AppendEvent calls (or between TEST_CASEs) route subsequent lines to
// the new path. The cross-TEST_CASE behaviour is exercised by the runtime-dir-change case
// below; this case keeps a single AuditDirGuard so the two in-fixture scenarios share one
// directory (cheaper than two guards per case).
TEST_CASE("BackendAuditTrail: file IO surface (begin/result + failure error string)") {
    AuditDirGuard guard;

    // Scenario 1: AppendBegin + AppendResult round-trip via ReadRecentEvents.
    {
        const std::string opId = MakeOperationId("phase3-begin-result");
        AppendBegin("create_issue", "test", "ABC-1", opId,
                    nlohmann::json{{"draft_summary", "[redacted-in-real-life]"}});
        AppendResult("create_issue", "test", "ABC-1", opId, true, "", nlohmann::json::object());

        REQUIRE(WaitForOperationLines(opId, 2) >= 2);

        const auto readResult = ReadRecentEvents(500);
        CHECK(readResult.has_value());
        const std::vector<nlohmann::json> events = readResult.value_or({});

        bool sawBegin = false;
        bool sawResult = false;
        for (const auto& e : events) {
            if (e.value("operation_id", std::string()) != opId)
                continue;
            CHECK(e.contains("timestamp_ms"));
            CHECK(e["action"].get<std::string>() == "create_issue");
            if (e["phase"].get<std::string>() == "begin")
                sawBegin = true;
            if (e["phase"].get<std::string>() == "result")
                sawResult = true;
        }
        CHECK(sawBegin);
        CHECK(sawResult);
    }

    // Scenario 2: AppendResult on failure carries the (un-redacted) error string.
    {
        const std::string opId = MakeOperationId("phase3-failure");
        AppendResult("update_issue", "test", "ABC-1", opId, false, "Backend error: 500", nlohmann::json::object());

        REQUIRE(WaitForOperationLines(opId, 1) >= 1);

        const std::vector<nlohmann::json> events = ReadRecentEvents(500).value_or({});
        const auto it = std::find_if(events.begin(), events.end(), [&](const nlohmann::json& e) {
            return e.value("operation_id", std::string()) == opId;
        });
        REQUIRE(it != events.end());
        CHECK((*it)["success"].get<bool>() == false);
        CHECK((*it)["error"].get<std::string>() == "Backend error: 500");
    }
}

TEST_CASE("BackendAuditTrail: long text in an event is cut at 1000 bytes and the event reads back") {
    const std::string mark = "... [truncated]";
    CHECK(RedactText("project", std::string(1500, 'a')) == std::string(1000, 'a') + mark);
    std::string accented; // 600 two-byte characters: byte 1000 is the start of one
    std::string accentedCut;
    for (int i = 0; i < 600; ++i) {
        accented += u8"\u00e9";
        if (i < 500) {
            accentedCut += u8"\u00e9";
        }
    }
    CHECK(RedactText("project", accented) == accentedCut + mark);

    AuditDirGuard guard;
    const std::string opId = MakeOperationId("long-text");
    AppendResult("update_issue", "test", "ABC-1", opId, false, accented, nlohmann::json{{"note", accented}});
    REQUIRE(WaitForOperationLines(opId, 1) >= 1);
    const std::vector<nlohmann::json> events = ReadRecentEvents(500).value_or({});
    const auto it = std::find_if(events.begin(), events.end(), [&](const nlohmann::json& e) {
        return e.value("operation_id", std::string()) == opId;
    });
    REQUIRE(it != events.end());
    CHECK((*it)["error"].get<std::string>() == accentedCut + mark);
    CHECK((*it)["data"]["note"].get<std::string>() == accentedCut + mark);
}

TEST_CASE("BackendAuditTrail: text cut inside a character, or not valid UTF-8, still gives a readable event") {
    const std::string mark = "... [truncated]";
    // Byte 1000 falls inside the three-byte character: the cut backs off to its start.
    const std::string euroAtLimit = std::string(999, '.') + u8"\u20ac" + std::string(500, '.');
    CHECK(RedactText("project", euroAtLimit) == std::string(999, '.') + mark);
    const std::string fourByteAtLimit = std::string(997, '.') + u8"\U0001F600" + std::string(500, '.');
    CHECK(RedactText("project", fourByteAtLimit) == std::string(997, '.') + mark);
    const std::string broken = std::string("half a character: \xC3") + " and the rest";

    AuditDirGuard guard;
    const std::string opId = MakeOperationId("cut-text");
    {
        const FieldEditAuditSource::ScopedOverride byTool(FieldEditAuditSource::kMcp);
        AppendResult("update_issue", "test", "ABC-1", opId, false, euroAtLimit, nlohmann::json{{"note", euroAtLimit}});
        AppendResult("update_issue", "test", "ABC-2", opId, false, broken, nlohmann::json{{"note", broken}});
    }
    REQUIRE(WaitForOperationLines(opId, 2) >= 2);
    const std::vector<nlohmann::json> events = ReadRecentEvents(500).value_or({});
    int seen = 0;
    for (const nlohmann::json& e : events) {
        if (e.value("operation_id", std::string()) != opId) {
            continue;
        }
        ++seen;
        CHECK(e.value("source", std::string()) == "test"); // the rest of the row is kept too
        CHECK(e.value("caller", std::string()) == "mcp");
        if (e.value("issue_key", std::string()) == "ABC-1") {
            CHECK(e["error"].get<std::string>() == std::string(999, '.') + mark);
            CHECK(e["data"]["note"].get<std::string>() == std::string(999, '.') + mark);
        } else {
            const std::string shown = std::string("half a character: ") + u8"\ufffd" + " and the rest";
            CHECK(e["error"].get<std::string>() == shown);
            CHECK(e["data"]["note"].get<std::string>() == shown);
        }
    }
    CHECK(seen == 2);
}

TEST_CASE("json_safe::DumpLossy writes what dump() writes, and replaces what dump() throws on") {
    const nlohmann::json plain = {{"a", 1}, {"text", u8"caf\u00e9 \u20ac"}, {"list", {true, nullptr, "x"}}};
    CHECK(smatchet::json_safe::DumpLossy(plain) == plain.dump());
    CHECK(smatchet::json_safe::DumpLossy(plain, 2) == plain.dump(2));
    const nlohmann::json broken = {{"text", std::string("a\xE2\x82z")}};
    CHECK_THROWS(broken.dump());
    const std::string text = smatchet::json_safe::DumpLossy(broken);
    std::string err;
    const nlohmann::json back = smatchet::json_safe::ParseBounded(text, err);
    REQUIRE(err.empty());
    CHECK(back["text"].get<std::string>() == std::string("a") + u8"\ufffd" + "z");
}

TEST_CASE("BackendAuditTrail: events a full writer queue dropped are counted in the file") {
    AuditDirGuard guard;
    const std::string opId = MakeOperationId("flood");
    const std::size_t posted = 700; // more than the queue holds
    {
        // The writer takes this lock for every line, so it waits here while the queue fills and overflows.
        smatchet::fileio::ScopedFileLock stall(GetAuditFilePath());
        REQUIRE(stall.Held());
        for (std::size_t i = 0; i < posted; ++i) {
            AppendResult("update_issue", "test", "ABC-1", opId, true, "", nlohmann::json{{"i", i}});
        }
    }
    REQUIRE(WaitForPendingWrites(std::chrono::seconds(30)));
    std::size_t written = 0;
    std::size_t dropped = 0;
    std::size_t records = 0;
    for (const nlohmann::json& e : ReadRecentEvents(2000).value_or({})) {
        if (e.value("action", std::string()) == "audit_events_dropped") {
            ++records;
            dropped += e["data"]["count"].get<std::size_t>();
            CHECK_FALSE(e.value("success", true));
            CHECK(e.value("phase", std::string()) == "result");
            CHECK(e.value("caller", std::string()) == "app");
        } else if (e.value("operation_id", std::string()) == opId) {
            ++written;
        }
    }
    CHECK(dropped > 0U);
    CHECK(written + dropped == posted); // every event is either in the file or counted
    CHECK(records >= 1U);
    CHECK(records <= 4U); // a few records for the whole flood, not one per line
}

TEST_CASE("BackendAuditTrail: a dropped-event count that could not be written is written later") {
    AuditDirGuard guard;
    namespace fs = ghc::filesystem;
    const std::string path = GetAuditFilePath();
    const std::string fallback = (fs::path(path).parent_path() / "smatchet_backend_audit_fallback.jsonl").string();
    std::error_code ec;
    // A directory where each file should be: no line can be written to either.
    REQUIRE(fs::create_directory(path, ec));
    REQUIRE(fs::create_directory(fallback, ec));
    const std::size_t posted = 700;
    {
        smatchet::fileio::ScopedFileLock stall(path);
        for (std::size_t i = 0; i < posted; ++i) {
            AppendResult("update_issue", "test", "ABC-1", "flood", true, "");
        }
    }
    REQUIRE(WaitForPendingWrites(std::chrono::seconds(30)));
    fs::remove(path, ec);
    REQUIRE_FALSE(ec);
    fs::remove(fallback, ec);

    AppendResult("update_issue", "test", "ABC-2", "after", true, "");
    REQUIRE(WaitForPendingWrites(std::chrono::seconds(30)));
    std::size_t dropped = 0;
    std::size_t after = 0;
    for (const nlohmann::json& e : ReadRecentEvents(2000).value_or({})) {
        if (e.value("action", std::string()) == "audit_events_dropped") {
            dropped += e["data"]["count"].get<std::size_t>();
        } else if (e.value("operation_id", std::string()) == "after") {
            ++after;
        }
    }
    CHECK(after == 1U);
    CHECK(dropped > 0U); // the flood's count outlived the writes that failed
    CHECK(dropped < posted);
}

TEST_CASE("BackendAuditTrail: an event written after a line that was cut short still reads back") {
    AuditDirGuard guard;
    {
        std::ofstream file(GetAuditFilePath(), std::ios::binary | std::ios::trunc);
        file << "{\"action\":\"update_issue\",\"operation_id\":\"cut"; // the disk was full, or the process died
        REQUIRE(file.good());
    }
    const std::string opId = MakeOperationId("after-cut");
    AppendResult("update_issue", "test", "ABC-1", opId, true, "");
    AppendResult("update_issue", "test", "ABC-2", opId, true, "");
    REQUIRE(WaitForPendingWrites(std::chrono::seconds(30)));
    const std::vector<nlohmann::json> events = ReadRecentEvents(500).value_or({});
    CHECK(std::count_if(events.begin(), events.end(),
                        [&](const nlohmann::json& e) { return e.value("operation_id", std::string()) == opId; }) == 2);
    std::ifstream file(GetAuditFilePath(), std::ios::binary);
    std::string line;
    int lines = 0;
    while (std::getline(file, line)) {
        ++lines;
        CHECK_FALSE(line.empty()); // only the line after the cut one starts with a line break
    }
    CHECK(lines == 3);
}

#if defined(__linux__)
TEST_CASE("BackendAuditTrail: a write that fails on a full disk is seen, and the dropped-event count is kept") {
    AuditDirGuard guard;
    const std::string path = GetAuditFilePath();
    REQUIRE(::symlink("/dev/full", path.c_str()) == 0); // opens, and every write fails with ENOSPC
    {
        smatchet::fileio::ScopedFileLock stall(path);
        REQUIRE(stall.Held());
        for (int i = 0; i < 700; ++i) { // more than the queue holds
            AppendResult("update_issue", "test", "ABC-1", "flood", true, "");
        }
    }
    REQUIRE(WaitForPendingWrites(std::chrono::seconds(30)));
    REQUIRE(::unlink(path.c_str()) == 0);

    AppendResult("update_issue", "test", "ABC-2", "after", true, "");
    REQUIRE(WaitForPendingWrites(std::chrono::seconds(30)));
    std::size_t dropped = 0;
    for (const nlohmann::json& e : ReadRecentEvents(2000).value_or({})) {
        if (e.value("action", std::string()) == "audit_events_dropped") {
            dropped += e["data"]["count"].get<std::size_t>();
        }
    }
    CHECK(dropped > 0U);
}
#endif

TEST_CASE("AuditDropLedger: one record when the queue empties or every few lines, and a failed one is kept") {
    AuditDropLedger ledger(4);
    CHECK(ledger.AfterLine(0, false) == 0U); // nothing dropped, nothing to record
    CHECK(ledger.AfterLine(0, true) == 0U);

    // A drop before every line: one record per four lines, not one per line.
    CHECK(ledger.AfterLine(1, false) == 0U);
    CHECK(ledger.AfterLine(1, false) == 0U);
    CHECK(ledger.AfterLine(1, false) == 0U);
    CHECK(ledger.AfterLine(1, false) == 4U);
    ledger.Recorded(4);
    CHECK(ledger.Unrecorded() == 0U);

    // The queue emptied: the count is recorded at once.
    CHECK(ledger.AfterLine(3, false) == 0U);
    CHECK(ledger.AfterLine(2, true) == 5U);
    // The record did not reach the file, so Recorded() is not called: the count is offered again, with new drops.
    CHECK(ledger.Unrecorded() == 5U);
    CHECK(ledger.AfterLine(0, true) == 5U);
    CHECK(ledger.AfterLine(2, true) == 7U);
    ledger.Recorded(7);
    CHECK(ledger.Unrecorded() == 0U);
    CHECK(ledger.AfterLine(0, true) == 0U);

    // Lines without drops do not bring the next record forward.
    for (int i = 0; i < 10; ++i) {
        CHECK(ledger.AfterLine(0, false) == 0U);
    }
    CHECK(ledger.AfterLine(1, false) == 0U);

    AuditDropLedger everyLine(0); // zero is taken as one
    CHECK(everyLine.AfterLine(1, false) == 1U);
}

TEST_CASE("AuditLineQueue: a full queue drops its oldest line and reports how many went") {
    AuditLineQueue queue(3);
    CHECK(queue.Empty());
    for (const char* line : {"1", "2", "3"}) {
        queue.Push(line);
    }
    std::size_t dropped = 99;
    CHECK(queue.Pop(dropped) == "1");
    CHECK(dropped == 0U);
    for (const char* line : {"4", "5", "6", "7"}) { // room for one; three of the oldest go
        queue.Push(line);
    }
    CHECK(queue.Size() == 3U);
    CHECK(queue.Pop(dropped) == "5");
    CHECK(dropped == 3U);
    CHECK(queue.Pop(dropped) == "6"); // reported once
    CHECK(dropped == 0U);
    CHECK(queue.Pop(dropped) == "7");
    CHECK(queue.Empty());

    AuditLineQueue one(0); // a capacity of zero still holds the newest line
    one.Push("a");
    one.Push("b");
    CHECK(one.Pop(dropped) == "b");
    CHECK(dropped == 1U);
}

// Runtime user-data-dir change: writer re-resolves GetAuditFilePath() per event, so events
// emitted after a SetUserDataDirectory swap land in the new directory's audit file, not the
// previous one's. Prior to the per-event re-resolve fix, the writer cached the path on first
// event and silently kept appending to the original location.
TEST_CASE("BackendAuditTrail: writer follows ConfigManager user-data dir change at runtime") {
    AuditDirGuard guardA;
    const std::string pathA = GetAuditFilePath();

    const std::string opIdA = MakeOperationId("rt-dir-A");
    AppendBegin("create_issue", "test", "ABC-1", opIdA, nlohmann::json::object());
    REQUIRE(WaitForOperationLinesAt(pathA, opIdA, 1) >= 1);

    AuditDirGuard guardB;
    const std::string pathB = GetAuditFilePath();
    REQUIRE(pathA != pathB);

    const std::string opIdB = MakeOperationId("rt-dir-B");
    AppendBegin("create_issue", "test", "DEF-2", opIdB, nlohmann::json::object());
    REQUIRE(WaitForOperationLinesAt(pathB, opIdB, 1) >= 1);

    CHECK(WaitForOperationLinesAt(pathA, opIdB, 1, 200) == 0);
    CHECK(WaitForOperationLinesAt(pathB, opIdA, 1, 200) == 0);
}

// The shared test guard owns its whole directory: audit lines still queued on the async writer, the `.lock`
// sidecars the file writers never delete, and anything a case nests under it. An empty-only rmdir used to keep
// every such directory in TMPDIR for good, one per guarded case per run.
TEST_CASE("TestEnvGuard: destruction drains queued audit lines and removes the whole directory") {
    std::string dir;
    {
        AuditDirGuard guard;
        dir = guard.Dir();
        // Queued but not waited for: the guard's destructor must drain them before it removes the directory.
        const std::string opId = MakeOperationId("guard-cleanup");
        AppendBegin("create_issue", "test", "ABC-1", opId, nlohmann::json::object());
        AppendResult("create_issue", "test", "ABC-1", opId, true, "", nlohmann::json::object());
        std::error_code ec;
        REQUIRE(ghc::filesystem::create_directories(ghc::filesystem::path(dir) / "nested" / "deeper", ec));
        std::ofstream(guard.DirWithSep() + "nested/deeper/file.txt") << "x";
        std::ofstream(guard.DirWithSep() + "smatchet_views.json.lock").flush();
    }
    std::error_code ec;
    CHECK_FALSE(ghc::filesystem::exists(dir, ec));
    CHECK(ConfigManager::GetUserDataDirectory().empty());
}

TEST_CASE("BackendAuditTrail: every row names its caller next to its source") {
    AuditDirGuard guard;
    const smatchet_tests::AuditEventWindow audit;
    AppendBegin("caller_probe", "jira_client", "ABC-1", "op", nlohmann::json::object());
    {
        const FieldEditAuditSource::ScopedOverride byScript(FieldEditAuditSource::kLua);
        AppendResult("caller_probe", "jira_client", "ABC-1", "op", true, std::string());
    }
    CHECK(audit.Attributions("caller_probe") ==
          std::vector<std::string>{"begin jira_client ui", "result jira_client lua"});
}

TEST_CASE("BackendAuditTrail: a server's error text keeps its row, without the secrets in it") {
    AuditDirGuard guard;
    const smatchet_tests::AuditEventWindow audit;
    // Quoted, because an unquoted Authorization value hides the rest of the line.
    std::string error = R"(rejected: "Authorization": "Bearer abc.def-123" ghp_0123456789abcdefghijABCDEFGHIJ012345 )";
    bool cut = false;
    SUBCASE("cut in the middle of a character") {
        cut = true;
        for (int i = 0; i < 700; ++i) {
            error += "\xC3\xA9"; // two bytes; the text before it has an even or odd length, so try both
        }
        SUBCASE("even") {}
        SUBCASE("odd") { error.insert(0, "x"); }
    }
    SUBCASE("invalid UTF-8") { error += "\xFF\xC3"; }
    // A replayed create keeps the error of each failed field, and of its files, in the data.
    AppendResult("error_probe", "github_client", "ABC-1", "op", false, error,
                 nlohmann::json{{"failed_fields", nlohmann::json::array({{{"field", "Labels"}, {"error", error}}})},
                                {"attachment_failure_summary", error}});
    CHECK(audit.Attributions("error_probe") == std::vector<std::string>{"result github_client ui failed"});
    CHECK(audit.Holds("error_probe", "rejected: "));
    CHECK(audit.Holds("error_probe", "Labels"));
    CHECK(audit.Holds("error_probe", "\xEF\xBF\xBD") == !cut); // a cut leaves no half character to replace
    CHECK_FALSE(audit.Holds("error_probe", "abc.def-123"));
    CHECK_FALSE(audit.Holds("error_probe", "ghp_"));
}

TEST_CASE("BackendAuditTrail: a secret that the length cap would split is scrubbed first") {
    const std::string error = std::string(980, '.') + " " + std::string(50, 'k');
    CHECK(RedactText("error", error).find("kk") == std::string::npos);
}
