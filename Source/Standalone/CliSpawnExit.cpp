// CliSpawnExit.cpp — how a `--spawn` child ended, and the error that says so. Its own small TU (like CliExitCodes.cpp)
// so the rules are unit-tested without linking the HTTP client. See tests/Core/CliSpawnExit.test.cpp.

#include "CliCommandRunner_Internal.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <functional>
#include <string>
#include <thread>
#include <utility>

namespace smatchet {
namespace cli {
namespace detail {

SpawnShutdown AwaitSpawnedChildExit(const std::function<SpawnedChildStatus(int&)>& poll, int timeoutMs, int pollMs,
                                    int& outExitCode) {
    const std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    for (;;) {
        int code = 0;
        switch (poll(code)) {
        case SpawnedChildStatus::Exited:
            outExitCode = code;
            return code == 0 ? SpawnShutdown::Clean : SpawnShutdown::Failed;
        case SpawnedChildStatus::Unknown:
            return SpawnShutdown::NotObservable;
        case SpawnedChildStatus::Running:
            break;
        }
        if (std::chrono::steady_clock::now() >= deadline)
            return SpawnShutdown::StillRunning;
        std::this_thread::sleep_for(std::chrono::milliseconds(pollMs));
    }
}

int ExitCodeForSpawnShutdown(SpawnShutdown shutdown) {
    return shutdown == SpawnShutdown::Failed ? kExitHandler : kExitOk;
}

std::string AppQuitRefusal(int httpStatus, const nlohmann::json& envelope) {
    if (httpStatus == 0)
        return std::string();
    if (httpStatus != 200)
        return "HTTP " + std::to_string(httpStatus);
    if (!envelope.is_object())
        return std::string();
    const auto ok = envelope.find("ok");
    if (ok == envelope.end() || !ok->is_boolean() || ok->get<bool>())
        return std::string();
    const auto error = envelope.find("error");
    if (error != envelope.end() && error->is_object()) {
        const auto code = error->find("code");
        if (code != error->end() && code->is_string())
            return code->get<std::string>();
    }
    return "error";
}

std::string AskChildToQuit(const std::function<std::string()>& ask, const std::function<void()>& pause,
                           const std::function<SpawnedChildStatus(int&)>& poll) {
    std::string refusal = ask();
    if (refusal == "rate-limited") { // it still accepts the parent, only not this soon
        pause();
        refusal = ask();
    }
    int exitCode = 0;
    if (!refusal.empty() && poll(exitCode) == SpawnedChildStatus::Exited)
        refusal.clear();
    return refusal;
}

SpawnedChildStatus ChildExitMemory::Poll(const std::function<SpawnedChildStatus(int&)>& query, int& outExitCode) {
    if (!exited_) {
        const SpawnedChildStatus status = query(exitCode_);
        if (status != SpawnedChildStatus::Exited)
            return status;
        exited_ = true;
    }
    outExitCode = exitCode_;
    return SpawnedChildStatus::Exited;
}

nlohmann::json MakeResultEnvelope(const std::string& command, nlohmann::json data) {
    nlohmann::json envelope = nlohmann::json::object();
    envelope["ok"] = true;
    envelope["command"] = command;
    envelope["data"] = std::move(data);
    return envelope;
}

nlohmann::json MakeChildDiedEnvelope(const std::string& command, const std::string& message, int exitCode,
                                     const std::string& logPath, const std::string& logTail) {
    nlohmann::json err = nlohmann::json::object();
    err["code"] = "child-died";
    err["message"] = message;
    err["childExitCode"] = exitCode;
    if (!logPath.empty())
        err["hint"] =
            "The child crashed (often an assert or a teardown failure) — read its captured output: " + logPath;
    if (!logTail.empty())
        err["logTail"] = logTail;
    nlohmann::json envelope = nlohmann::json::object();
    envelope["ok"] = false;
    envelope["command"] = command;
    envelope["error"] = std::move(err);
    return envelope;
}

} // namespace detail
} // namespace cli
} // namespace smatchet
