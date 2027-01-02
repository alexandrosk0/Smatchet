#include <algorithm>
#include <doctest/doctest.h>

#include "Commands/Scenarios/ScenarioCaptureSizing.h"

#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using nlohmann::json;

namespace {

// `text` with // comments blanked, so prose about restoring is not read as code. The scenario sources hold no
// "//" inside a string literal on a line that matters here.
std::string WithoutLineComments(std::string text) {
    for (std::size_t at = text.find("//"); at != std::string::npos; at = text.find("//", at)) {
        const std::size_t eol = text.find('\n', at);
        text.erase(at, (eol == std::string::npos ? text.size() : eol) - at);
    }
    return text;
}

// The body of every `OnFinish` definition in `code`, without its outer braces.
std::vector<std::string> OnFinishBodies(const std::string& code) {
    std::vector<std::string> bodies;
    for (std::size_t at = code.find("OnFinish("); at != std::string::npos; at = code.find("OnFinish(", at + 1)) {
        const std::size_t open = code.find_first_of("{;", at);
        if (open == std::string::npos || code[open] == ';') {
            continue; // a declaration
        }
        int depth = 1;
        std::size_t end = open + 1;
        for (; end < code.size() && depth > 0; ++end) {
            depth += code[end] == '{' ? 1 : (code[end] == '}' ? -1 : 0);
        }
        bodies.push_back(code.substr(open + 1, end - open - 1));
    }
    return bodies;
}

// The first statement of `body` that puts state back in the frame being captured; empty when there is none. A
// restore is a call or a g_ui write that says so ("restore", "unpin", "saved", "prev"), outside
// QueuePostCaptureRestore(...). A write through an alias is not seen.
std::string InlineRestore(std::string body) {
    const std::string queue = "QueuePostCaptureRestore(";
    for (std::size_t at = body.find(queue); at != std::string::npos; at = body.find(queue, at)) {
        int depth = 1;
        std::size_t end = at + queue.size();
        for (; end < body.size() && depth > 0; ++end) {
            depth += body[end] == '(' ? 1 : (body[end] == ')' ? -1 : 0);
        }
        body.erase(at, end - at);
    }
    std::size_t start = 0;
    while (start < body.size()) {
        const std::size_t stop = body.find(';', start);
        const std::string statement = body.substr(start, stop == std::string::npos ? stop : stop - start);
        // A statement that fills the result JSON only reports; it restores nothing.
        const bool reports = statement.find("out[") != std::string::npos;
        const bool restores =
            !reports && statement.find('(') != std::string::npos &&
            (statement.find("estore") != std::string::npos || statement.find("npin") != std::string::npos);
        const std::size_t assign = statement.find('=');
        const bool writesSaved = !reports && statement.find("g_ui.") != std::string::npos &&
                                 (statement.find("saved", assign) != std::string::npos ||
                                  statement.find("prev", assign) != std::string::npos);
        if (restores || writesSaved) {
            return statement;
        }
        start = stop == std::string::npos ? body.size() : stop + 1;
    }
    return std::string();
}

} // namespace

TEST_CASE("screenshot scenarios: the restore check tells an inline unwind from a queued one") {
    const std::string head = "json OnFinish(Host&) override { g_ui.requestScreenshot = true; ";
    const auto check = [&head](const std::string& rest) {
        const std::vector<std::string> bodies = OnFinishBodies(WithoutLineComments(head + rest + " return out; }"));
        REQUIRE(bodies.size() == 1);
        return InlineRestore(bodies.front());
    };
    CHECK_FALSE(check("RestoreCaptureQuiesce();").empty());
    CHECK_FALSE(check("restoreState();").empty());
    CHECK_FALSE(check("g_ui.cfg.UiMode = savedUiMode_;").empty());
    CHECK_FALSE(check("g_ui.cfg.UiMode = prevUiMode_;").empty());
    CHECK_FALSE(check("unpin();").empty());
    CHECK(check("out[\"restored\"] = wasRestored();").empty());
    CHECK(check("QueuePostCaptureRestore(RestoreCaptureQuiesce);").empty());
    CHECK(check("QueuePostCaptureRestore([s] { Restore(s, (1)); });").empty());
    CHECK(check("// restoreState() would be too early\n").empty());
    CHECK(OnFinishBodies("json OnFinish(Host&) override;").empty());
}

TEST_CASE("screenshot scenarios: no OnFinish restores state before the captured frame is drawn") {
    const ghc::filesystem::path dir =
        ghc::filesystem::path(SMATCHET_TESTS_REPO_ROOT) / "Source/Core/src/Commands/Scenarios";
    std::size_t checked = 0;
    for (const auto& entry : ghc::filesystem::directory_iterator(dir)) {
        if (entry.path().extension() != ".cpp") {
            continue;
        }
        std::ifstream in(entry.path().string(), std::ios::binary);
        const std::string code =
            WithoutLineComments(std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()));
        if (code.find("g_ui.requestScreenshot = true") == std::string::npos) {
            continue;
        }
        for (const std::string& body : OnFinishBodies(code)) {
            ++checked;
            const std::string offender = InlineRestore(body);
            INFO(entry.path().filename().string(), ": hand this to QueuePostCaptureRestore: ", offender);
            CHECK(offender.empty());
        }
    }
    CHECK(checked >= 5); // the scan found the scenarios
}

TEST_CASE("scenarios: none overrides who may start it") {
    // IScenario::LocalUserOnly() is true unless a scenario overrides it. This scan sees every scenario source,
    // including the ones a build leaves out. A scenario that must be open to an MCP client or a script is added
    // to `allowed` by hand, with the review that needs.
    const std::vector<std::string> allowed = {};
    const ghc::filesystem::path root = ghc::filesystem::path(SMATCHET_TESTS_REPO_ROOT) / "Source/Core";
    std::size_t scanned = 0;
    std::vector<std::string> overriding;
    for (const char* sub : {"src/Commands/Scenarios", "include/Commands/Scenarios"}) {
        for (const auto& entry : ghc::filesystem::directory_iterator(root / sub)) {
            const std::string ext = entry.path().extension().string();
            if (ext != ".cpp" && ext != ".h") {
                continue;
            }
            ++scanned;
            std::ifstream in(entry.path().string(), std::ios::binary);
            const std::string code =
                WithoutLineComments(std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()));
            const std::size_t at = code.find("LocalUserOnly() const"); // a declaration, not a call
            if (at != std::string::npos && entry.path().filename() != "IScenario.h") {
                overriding.push_back(entry.path().filename().string());
            }
        }
    }
    CHECK(scanned >= 30); // the scan found the scenarios
    std::sort(overriding.begin(), overriding.end());
    std::string names;
    for (const std::string& name : overriding) {
        names += name + " ";
    }
    INFO("files that override LocalUserOnly(): ", names);
    CHECK(overriding == allowed);
}

TEST_CASE("scenario capture sizing defaults to bucket-C golden dimensions") {
    const smatchet::cmd::ScenarioCaptureSize size = smatchet::cmd::ParseScenarioCaptureSize(json::object());

    CHECK(size.Width == 1920);
    CHECK(size.Height == 1009);
}

TEST_CASE("scenario capture sizing accepts CLI string dimensions") {
    json args;
    args["windowWidth"] = "1600";
    args["windowHeight"] = "900";

    const smatchet::cmd::ScenarioCaptureSize size = smatchet::cmd::ParseScenarioCaptureSize(args);

    CHECK(size.Width == 1600);
    CHECK(size.Height == 900);
}

// The resize a screenshot scenario stages is only a REQUEST the window system may clamp. On the
// bucket-C Windows runner a 1920x1009 request came back as a 1028x749 framebuffer (Win32
// MaxTrackSize caps a top-level window near the virtual desktop size), the scenario still
// reported ok, and the golden diff could only say `dimension mismatch` — which the lane's
// sanctioned mask swallowed, leaving bucket-C green while it compared nothing (#2092). A capture
// at any size other than the one requested is an unusable golden-diff input, never a near-miss.
TEST_CASE("VerifyScenarioCaptureSize rejects every capture that is not exactly the requested size") {
    smatchet::cmd::ScenarioCaptureSize requested;
    requested.Width = 1920;
    requested.Height = 1009;

    SUBCASE("exact match passes with no message") {
        const auto verdict = smatchet::cmd::VerifyScenarioCaptureSize(requested, 1920, 1009);
        CHECK(verdict.Ok);
        CHECK(verdict.Message.empty());
    }
    SUBCASE("the observed runner clamp is rejected and names both sizes") {
        const auto verdict = smatchet::cmd::VerifyScenarioCaptureSize(requested, 1028, 749);
        REQUIRE_FALSE(verdict.Ok);
        CHECK(verdict.Message.find("1028x749") != std::string::npos);
        CHECK(verdict.Message.find("1920x1009") != std::string::npos);
    }
    SUBCASE("an off-by-one in either axis is still a reject — no tolerance band") {
        CHECK_FALSE(smatchet::cmd::VerifyScenarioCaptureSize(requested, 1919, 1009).Ok);
        CHECK_FALSE(smatchet::cmd::VerifyScenarioCaptureSize(requested, 1920, 1008).Ok);
        CHECK_FALSE(smatchet::cmd::VerifyScenarioCaptureSize(requested, 1921, 1010).Ok);
    }
    SUBCASE("a transposed capture is a reject, not a match on area") {
        CHECK_FALSE(smatchet::cmd::VerifyScenarioCaptureSize(requested, 1009, 1920).Ok);
    }
    SUBCASE("no capture recorded is not a pass") {
        for (const int bad : {0, -1}) {
            CHECK_FALSE(smatchet::cmd::VerifyScenarioCaptureSize(requested, bad, 1009).Ok);
            CHECK_FALSE(smatchet::cmd::VerifyScenarioCaptureSize(requested, 1920, bad).Ok);
        }
        // The never-captured verdict must still say what was expected, so a silent
        // no-capture is as attributable as a wrong-sized one.
        const auto verdict = smatchet::cmd::VerifyScenarioCaptureSize(requested, -1, -1);
        CHECK(verdict.Message.find("1920x1009") != std::string::npos);
    }
    SUBCASE("the narrow user-info geometry is judged on its own requested size") {
        smatchet::cmd::ScenarioCaptureSize narrow;
        narrow.Width = 480;
        narrow.Height = 1009;
        CHECK(smatchet::cmd::VerifyScenarioCaptureSize(narrow, 480, 1009).Ok);
        // Width survived the clamp, height did not — the exact bucket-C narrow-lane shape.
        CHECK_FALSE(smatchet::cmd::VerifyScenarioCaptureSize(narrow, 480, 749).Ok);
    }
}

TEST_CASE("scenario capture sizing clamps tiny or malformed dimensions") {
    json args;
    args["windowWidth"] = 12;
    args["windowHeight"] = "not-a-number";

    const smatchet::cmd::ScenarioCaptureSize size = smatchet::cmd::ParseScenarioCaptureSize(args);

    CHECK(size.Width == 320);
    CHECK(size.Height == 1009);
}
