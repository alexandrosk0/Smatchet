// P4AnnotateE2E — end-to-end exercise of `P4AnnotateFile` against the
// FakeP4Runner runner-seam fake. Slice 3 of autonomous-debugging-no-creds.
//
// Drives the real `P4Annotate.cpp:P4RunCommand` → `P4AnnotateFile` parse loop via
// `AnnotateAnalysisConfig::P4RunOverride`. Zero subprocess spawn, zero p4 server,
// zero credentials.

#include <doctest/doctest.h>

#include "FakeP4Runner.h"
#include "P4Annotate.h"
#include "Win32PickFiles.h"

#include <ghc/filesystem.hpp>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace {

std::string FixturePath(const char* leaf) {
    // SMATCHET_TESTS_REPO_ROOT is wired from tests/CMakeLists.txt.
    return std::string(SMATCHET_TESTS_REPO_ROOT) + "/tests/fixtures/p4/" + leaf;
}

AnnotateAnalysisConfig MakeCfgFromFixture(smatchet_tests::FakeP4Runner& runner, const char* leaf) {
    runner.LoadFromFile(FixturePath(leaf));
    AnnotateAnalysisConfig cfg;
    cfg.P4RunOverride = runner.AsCallback();
    return cfg;
}

} // namespace

TEST_CASE("P4AnnotateFile: happy path returns one P4AnnotatedLine per source line") {
    smatchet_tests::FakeP4Runner runner;
    AnnotateAnalysisConfig cfg = MakeCfgFromFixture(runner, "annotate_happy.json");

    Result<std::vector<P4AnnotatedLine>> result = P4AnnotateFile(cfg, "//depot/foo.cpp", "");
    REQUIRE(result.has_value());
    const std::vector<P4AnnotatedLine>& rows = result.value();
    REQUIRE(rows.size() == 3u);
    CHECK(rows[0].SourceLine == 1);
    CHECK(rows[0].Changelist == "12345");
    CHECK(rows[0].User == "alice");
    CHECK(rows[0].Code == "#include <cstdio>");
    CHECK(rows[1].Changelist == "12346");
    CHECK(rows[1].User == "bob");
    CHECK(rows[2].Changelist == "12347");
    CHECK(rows[2].User == "carol");
    CHECK(rows[2].Code == "  return 0;"); // indentation kept (#3156)
    CHECK(runner.CallCount() == 1);
}

TEST_CASE("P4AnnotateFile: empty file produces empty row vector with no error") {
    smatchet_tests::FakeP4Runner runner;
    AnnotateAnalysisConfig cfg = MakeCfgFromFixture(runner, "annotate_happy.json");

    Result<std::vector<P4AnnotatedLine>> result = P4AnnotateFile(cfg, "//depot/empty.cpp", "");
    REQUIRE(result.has_value());
    CHECK(result.value().empty());
}

TEST_CASE("P4AnnotateFile: non-zero p4 exit surfaces error and empty rows") {
    smatchet_tests::FakeP4Runner runner;
    AnnotateAnalysisConfig cfg = MakeCfgFromFixture(runner, "annotate_happy.json");

    Result<std::vector<P4AnnotatedLine>> result = P4AnnotateFile(cfg, "//depot/missing.cpp", "");
    CHECK_FALSE(result.has_value());
    CHECK_FALSE(result.error().empty());
}

TEST_CASE("P4AnnotateFile: stdout-capped fixture still parses available lines") {
    // Fake encodes a capped stdout as a stderr note + truncated stdout. The
    // production code logs the cap but still parses whatever stdout it got.
    smatchet_tests::FakeP4Runner runner;
    AnnotateAnalysisConfig cfg = MakeCfgFromFixture(runner, "annotate_happy.json");

    Result<std::vector<P4AnnotatedLine>> result = P4AnnotateFile(cfg, "//depot/capped.cpp", "");
    REQUIRE(result.has_value());
    const std::vector<P4AnnotatedLine>& rows = result.value();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].Changelist == "12348");
    CHECK(rows[0].User == "dave");
}

TEST_CASE("P4 commands are not run with a value p4 would read as an option") {
    smatchet_tests::FakeP4Runner runner;
    const AnnotateAnalysisConfig cfg = MakeCfgFromFixture(runner, "annotate_happy.json");

    CHECK_FALSE(P4AnnotateFile(cfg, "-x", "").has_value());
    CHECK_FALSE(P4AnnotateFile(cfg, "//depot/foo.cpp", "1\n2").has_value());
    CHECK_FALSE(P4AnnotateLine(cfg, "--field", 1, "").Error.empty());
    CHECK_FALSE(P4ChangesForUser(cfg, "-a", 5).has_value());
    P4ChangelistDescribeCache cache(4);
    CHECK_FALSE(cache.GetOrFetch(cfg, "-S").Error.empty());
    CHECK(runner.CallCount() == 0);
}

TEST_CASE("P4AnnotateFile: timeout (override returns false) surfaces failed-to-run error") {
    smatchet_tests::FakeP4Runner runner;
    AnnotateAnalysisConfig cfg = MakeCfgFromFixture(runner, "annotate_happy.json");

    Result<std::vector<P4AnnotatedLine>> result = P4AnnotateFile(cfg, "//depot/timeout.cpp", "");
    CHECK_FALSE(result.has_value());
    CHECK_FALSE(result.error().empty());
}

// The fake distinguishes a TIMEOUT (process launched, watchdog killed it: exit 124)
// from a SPAWN FAILURE (process never launched: simulate_spawn_fail / exit -1). Both
// collapse to P4RunCommand's `return false` "failed to run" shape at the production
// layer, so assert the distinction directly on the runner-seam callback.
TEST_CASE("FakeP4Runner: timeout vs spawn-fail are distinguishable at the callback seam") {
    smatchet_tests::FakeP4Runner runner;
    AnnotateAnalysisConfig cfg = MakeCfgFromFixture(runner, "annotate_happy.json");
    const AnnotateAnalysisConfig::P4RunCommandFn& cb = cfg.P4RunOverride;

    // Timeout: returns false, but preserves the distinct 124 exit code.
    {
        int exit = 999;
        std::string out, errOut;
        const bool ran = cb({"annotate", "-u", "-c", "-q", "//depot/timeout.cpp"}, exit, out, errOut);
        CHECK_FALSE(ran);
        CHECK(exit == smatchet_tests::kFakeP4TimeoutExit);
        CHECK_FALSE(errOut.empty());
    }
    // Spawn failure: returns false with the spawn-fail sentinel (-1), NOT 124.
    {
        int exit = 999;
        std::string out, errOut;
        const bool ran = cb({"annotate", "-u", "-c", "-q", "//depot/spawnfail.cpp"}, exit, out, errOut);
        CHECK_FALSE(ran);
        CHECK(exit == smatchet_tests::kFakeP4SpawnFailExit);
        CHECK(exit != smatchet_tests::kFakeP4TimeoutExit);
        CHECK_FALSE(errOut.empty());
    }
    // Non-zero COMPLETED exit (missing.cpp → exit 1): returns true so the production
    // non-zero-exit error path runs — must NOT be mistaken for a spawn-fail/timeout.
    {
        int exit = 999;
        std::string out, errOut;
        const bool ran = cb({"annotate", "-u", "-c", "-q", "//depot/missing.cpp"}, exit, out, errOut);
        CHECK(ran);
        CHECK(exit == 1);
    }
}

TEST_CASE("P4RunCommand: a caller's timeout ends a hung program long before the configured one") {
    // The one case here that starts a process: a system program that waits, standing in for a p4 that hangs.
    AnnotateAnalysisConfig cfg;
#if defined(_WIN32)
    cfg.P4Executable = "ping";
    const std::vector<std::string> args = {"-n", "30", "127.0.0.1"};
#else
    cfg.P4Executable = "sleep";
    const std::vector<std::string> args = {"30"};
#endif
    int code = 0;
    std::string out;
    std::string err;
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    REQUIRE(P4RunCommand(cfg, args, code, out, err, 300));
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(15));
    CHECK(code != 0);
    CHECK(err.find("timed out") != std::string::npos);
}

TEST_CASE("PickSetsImportFolder: picking the p4 executable leaves the import folder alone") {
    CHECK(PickSetsImportFolder(true, "C:/shots"));
    CHECK_FALSE(PickSetsImportFolder(false, "C:/Program Files/Perforce"));
    CHECK_FALSE(PickSetsImportFolder(true, ""));
}

#if !defined(_WIN32)
TEST_CASE("CheckP4Executable: a program named p4 that hangs is stopped by the probe's own timeout") {
    // POSIX only: a shell script stands in for the hung program, and only a file named p4 is run.
    const ghc::filesystem::path dir = ghc::filesystem::temp_directory_path() / "smatchet-p4-probe-timeout-test";
    ghc::filesystem::create_directories(dir);
    const ghc::filesystem::path exe = dir / "p4";
    {
        std::ofstream script(exe.string());
        script << "#!/bin/sh\nexec sleep 30\n";
    }
    ghc::filesystem::permissions(exe, ghc::filesystem::perms::owner_all);
    const AnnotateAnalysisConfig cfg; // its own limit is two minutes
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    const P4ExecutableCheck check = CheckP4Executable(cfg, exe.string(), true, 300);
    CHECK(check.FileFound); // Browse may start in its folder although it does not run
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(15));
    CHECK_FALSE(check.Ok);
    CHECK(check.Message.find("timed out") != std::string::npos);
    std::error_code ec;
    ghc::filesystem::remove_all(dir, ec);
}
#endif

namespace {

std::string HelperPath(const char* name) {
    std::string path = std::string(SMATCHET_TEST_HELPER_DIR) + "/" + name;
#if defined(_WIN32)
    path += ".exe";
#endif
    return path;
}

/// Sets an environment variable of this process for one scope and puts the old state back.
class ScopedEnv {
  public:
    ScopedEnv(const char* name, const char* value) : name_(name) {
        const char* const old = std::getenv(name);
        had_ = old != nullptr;
        old_ = had_ ? old : "";
        Set(value);
    }
    ~ScopedEnv() { Set(had_ ? old_.c_str() : nullptr); }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

  private:
    void Set(const char* value) {
#if defined(_WIN32)
        _putenv_s(name_.c_str(), value != nullptr ? value : "");
#else
        if (value != nullptr) {
            ::setenv(name_.c_str(), value, 1);
        } else {
            ::unsetenv(name_.c_str());
        }
#endif
    }
    std::string name_;
    std::string old_;
    bool had_ = false;
};

/// What the p4 child sees as `name`; "<unset>" when it does not see it.
std::string SeenByP4(const char* name) {
    AnnotateAnalysisConfig cfg;
    cfg.P4Executable = HelperPath("subproc_helper_env");
    int code = -1;
    std::string out;
    std::string err;
    REQUIRE(P4RunCommand(cfg, {name}, code, out, err));
    return code == 0 ? out : "<unset>";
}

} // namespace

TEST_CASE("P4RunCommand: p4 gets its own login variables, and no other secret (#3155)") {
    const ScopedEnv passwd("P4PASSWD", "ticket-1");
    const ScopedEnv agent("SSH_AUTH_SOCK", "/run/agent");
    const ScopedEnv port("P4PORT", "ssl:host:1666");
    const ScopedEnv token("GH_TOKEN", "gh-secret");
    const ScopedEnv apiKey("SMATCHET_TEST_API_KEY", "api-secret");
    CHECK(SeenByP4("P4PASSWD") == "ticket-1");
    CHECK(SeenByP4("SSH_AUTH_SOCK") == "/run/agent");
    CHECK(SeenByP4("P4PORT") == "ssl:host:1666");
    CHECK(SeenByP4("GH_TOKEN") == "<unset>");
    CHECK(SeenByP4("SMATCHET_TEST_API_KEY") == "<unset>");
}

TEST_CASE("P4RunCommand: a cancelled call never starts p4 (#3279)") {
    int runs = 0;
    AnnotateAnalysisConfig cfg;
    cfg.P4RunOverride = [&runs](const std::vector<std::string>&, int& code, std::string&, std::string&) {
        ++runs;
        code = 0;
        return true;
    };
    const P4CancelFlag cancel = std::make_shared<std::atomic<bool>>(true);
    int code = 0;
    std::string out;
    std::string err;
    CHECK_FALSE(P4RunCommand(cfg, {"users"}, code, out, err, 0, cancel));
    CHECK(P4UserForEmail(cfg, "a@example.com", cancel).empty());
    CHECK_FALSE(P4ChangesForUser(cfg, "a", 5, cancel).has_value());
    CHECK(runs == 0);
    cancel->store(false);
    CHECK(P4RunCommand(cfg, {"users"}, code, out, err, 0, cancel));
    CHECK(runs == 1);
}

TEST_CASE("P4RunCommand: cancelling stops a p4 that is running (#3279)") {
    AnnotateAnalysisConfig cfg;
    cfg.P4Executable = HelperPath("subproc_helper_sleep");
    const P4CancelFlag cancel = std::make_shared<std::atomic<bool>>(false);
    std::thread canceller([cancel]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        cancel->store(true);
    });
    int code = 0;
    std::string out;
    std::string err;
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    CHECK_FALSE(P4RunCommand(cfg, {"30000"}, code, out, err, 0, cancel));
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(10));
    canceller.join();
}

TEST_CASE("P4AnnotateLine: the snippet of an indented line has no indentation (#3156)") {
    smatchet_tests::FakeP4Runner runner;
    const AnnotateAnalysisConfig cfg = MakeCfgFromFixture(runner, "annotate_happy.json");
    CHECK(P4AnnotateLine(cfg, "//depot/foo.cpp", 3, "").LineSnippet == "return 0;");
}

TEST_CASE("P4ChangelistDescribeCache: a cancelled describe is not remembered as an answer") {
    int runs = 0;
    AnnotateAnalysisConfig cfg;
    cfg.P4RunOverride = [&runs](const std::vector<std::string>&, int& code, std::string& out, std::string&) {
        ++runs;
        code = 0;
        out = "Change 7 by alice@ws on 2026/04/09\n\n\tFix\n";
        return true;
    };
    P4ChangelistDescribeCache cache;
    const P4CancelFlag cancel = std::make_shared<std::atomic<bool>>(true);
    CHECK_FALSE(cache.GetOrFetch(cfg, "7", cancel).Loaded);
    CHECK(runs == 0);
    CHECK(cache.GetOrFetch(cfg, "7").Author == "alice");
    CHECK(runs == 1);
}
