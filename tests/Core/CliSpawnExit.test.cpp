// CliSpawnExit.test.cpp — a `--spawn` child that crashes once its result is written fails the run
// (Source/Standalone/CliSpawnExit.cpp). scripts/dev/test-spawn-outcome.sh asks the real app for the same.

#include "CliCommandRunner_Internal.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <functional>
#include <string>

using smatchet::cli::detail::AwaitSpawnedChildExit;
using smatchet::cli::detail::MakeChildDiedEnvelope;
using smatchet::cli::detail::SpawnedChildStatus;
using smatchet::cli::detail::SpawnShutdown;

namespace {

/// Running for the first `runningPolls` polls, then exited with `exitCode`.
std::function<SpawnedChildStatus(int&)> ExitsAfter(int& polls, int runningPolls, int exitCode) {
    return [&polls, runningPolls, exitCode](int& outCode) {
        if (++polls <= runningPolls) {
            return SpawnedChildStatus::Running;
        }
        outCode = exitCode;
        return SpawnedChildStatus::Exited;
    };
}

} // namespace

TEST_CASE("AwaitSpawnedChildExit tells a clean shutdown from a crash") {
    int polls = 0;
    int code = -1;
    CHECK(AwaitSpawnedChildExit(ExitsAfter(polls, 2, 0), 10000, 1, code) == SpawnShutdown::Clean);
    CHECK(code == 0);
    CHECK(polls == 3);

    polls = 0;
    CHECK(AwaitSpawnedChildExit(ExitsAfter(polls, 2, 134), 10000, 1, code) == SpawnShutdown::Failed);
    CHECK(code == 134);

    // A Windows crash code is a large unsigned value, so negative as an int.
    polls = 0;
    CHECK(AwaitSpawnedChildExit(ExitsAfter(polls, 0, -1073741819), 10000, 1, code) == SpawnShutdown::Failed);
    CHECK(code == -1073741819);
}

TEST_CASE("AwaitSpawnedChildExit gives up on a child that keeps running") {
    int polls = 0;
    int code = -1;
    CHECK(AwaitSpawnedChildExit(ExitsAfter(polls, 1000000, 0), 5, 1, code) == SpawnShutdown::StillRunning);
    CHECK(polls >= 1);
    CHECK(code == -1);
}

TEST_CASE("AwaitSpawnedChildExit still looks once when there is no time to wait") {
    int polls = 0;
    int code = -1;
    CHECK(AwaitSpawnedChildExit(ExitsAfter(polls, 0, 3), 0, 1, code) == SpawnShutdown::Failed);
    CHECK(polls == 1);
}

TEST_CASE("AwaitSpawnedChildExit does not wait for a child it cannot observe") {
    int polls = 0;
    int code = -1;
    const auto unknown = [&polls](int&) {
        ++polls;
        return SpawnedChildStatus::Unknown;
    };
    CHECK(AwaitSpawnedChildExit(unknown, 10000, 1, code) == SpawnShutdown::NotObservable);
    CHECK(polls == 1);
}

TEST_CASE("only a crash fails a --spawn run whose command succeeded") {
    using smatchet::cli::detail::ExitCodeForSpawnShutdown;
    CHECK(ExitCodeForSpawnShutdown(SpawnShutdown::Failed) == smatchet::cli::detail::kExitHandler);
    CHECK(ExitCodeForSpawnShutdown(SpawnShutdown::Clean) == smatchet::cli::detail::kExitOk);
    CHECK(ExitCodeForSpawnShutdown(SpawnShutdown::StillRunning) == smatchet::cli::detail::kExitOk);
    CHECK(ExitCodeForSpawnShutdown(SpawnShutdown::NotObservable) == smatchet::cli::detail::kExitOk);
}

TEST_CASE("ChildExitMemory reports an exit again although the OS hands it out once") {
    smatchet::cli::detail::ChildExitMemory memory;
    int queries = 0;
    // Like waitpid: running, then the exit, then "no such child".
    const auto query = [&queries](int& outCode) {
        ++queries;
        if (queries == 2) {
            outCode = 139;
            return SpawnedChildStatus::Exited;
        }
        return queries == 1 ? SpawnedChildStatus::Running : SpawnedChildStatus::Unknown;
    };
    int code = -1;
    CHECK(memory.Poll(query, code) == SpawnedChildStatus::Running);
    CHECK(code == -1);
    CHECK(memory.Poll(query, code) == SpawnedChildStatus::Exited);
    CHECK(code == 139);

    // A copy keeps it (the parent moves the tracker around).
    smatchet::cli::detail::ChildExitMemory copy = memory;
    code = -1;
    CHECK(copy.Poll(query, code) == SpawnedChildStatus::Exited);
    CHECK(code == 139);
    CHECK(queries == 2);
}

TEST_CASE("MakeChildDiedEnvelope says what died and where to look") {
    const nlohmann::json env = MakeChildDiedEnvelope("ui_test.run", "crashed", 139, "/tmp/x.log", "assert");
    CHECK(env.at("ok") == false);
    CHECK(env.at("command") == "ui_test.run");
    CHECK_FALSE(env.contains("data"));
    CHECK(env.at("error").at("code") == "child-died");
    CHECK(env.at("error").at("message") == "crashed");
    CHECK(env.at("error").at("childExitCode") == 139);
    CHECK(env.at("error").at("logTail") == "assert");
    CHECK(env.at("error").at("hint").get<std::string>().find("/tmp/x.log") != std::string::npos);
}

TEST_CASE("MakeChildDiedEnvelope leaves out what is not known") {
    const nlohmann::json env = MakeChildDiedEnvelope("app.version", "crashed", 1, "", "");
    CHECK_FALSE(env.at("error").contains("hint"));
    CHECK_FALSE(env.at("error").contains("logTail"));
}

TEST_CASE("MakeResultEnvelope wraps the data of a finished command") {
    const nlohmann::json env = smatchet::cli::detail::MakeResultEnvelope("app.version", {{"version", "1"}});
    CHECK(env.at("ok") == true);
    CHECK(env.at("command") == "app.version");
    CHECK(env.at("data").at("version") == "1");
}

TEST_CASE("AppQuitRefusal: only an answer that says no is a refusal") {
    using smatchet::cli::detail::AppQuitRefusal;
    const nlohmann::json none;
    // The command changed the MCP token, so the app answers the parent's one-time token with 401 (#3479).
    CHECK(AppQuitRefusal(401, none) == "HTTP 401");
    CHECK(AppQuitRefusal(429, none) == "HTTP 429");
    CHECK(AppQuitRefusal(200, {{"ok", false}, {"error", {{"code", "rate-limited"}}}}) == "rate-limited");
    CHECK(AppQuitRefusal(200, {{"ok", false}}) == "error");
    CHECK(AppQuitRefusal(200, {{"ok", false}, {"error", "text"}}) == "error");

    CHECK(AppQuitRefusal(200, {{"ok", true}}).empty());
    // No answer is no refusal: a child that hangs while it is asked must still be reported as not exiting.
    CHECK(AppQuitRefusal(0, none).empty());
    CHECK(AppQuitRefusal(200, none).empty());
    CHECK(AppQuitRefusal(200, {{"ok", "yes"}}).empty());
}

TEST_CASE("NextSpawnQuitStep: a refusal ends the child, a rate limit gets one more try") {
    using smatchet::cli::detail::NextSpawnQuitStep;
    using smatchet::cli::detail::SpawnQuitStep;
    CHECK(NextSpawnQuitStep("HTTP 401", false, false) == SpawnQuitStep::Stop);
    CHECK(NextSpawnQuitStep("rate-limited", false, false) == SpawnQuitStep::AskAgain);
    CHECK(NextSpawnQuitStep("rate-limited", true, false) == SpawnQuitStep::Stop); // never a second wait
    CHECK(NextSpawnQuitStep("HTTP 401", true, false) == SpawnQuitStep::Stop);

    // It took the request or did not answer: a child that hangs must still be reported as not exiting.
    CHECK(NextSpawnQuitStep("", false, false) == SpawnQuitStep::Leave);
    CHECK(NextSpawnQuitStep("", true, false) == SpawnQuitStep::Leave);
    // One that ended by itself may have crashed: its exit code has to be looked at.
    CHECK(NextSpawnQuitStep("HTTP 401", false, true) == SpawnQuitStep::Leave);
    CHECK(NextSpawnQuitStep("rate-limited", false, true) == SpawnQuitStep::Leave);
}
