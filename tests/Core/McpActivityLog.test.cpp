#include <doctest/doctest.h>

#include "Diagnostics/McpActivityLog.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

using smatchet::McpActivityLog;

TEST_CASE("McpActivityLog keeps the newest lines with their time of day") {
    McpActivityLog log;
    CHECK(log.Lines().empty());
    log.Append("one", 2);
    log.Append("two", 2);
    log.Append("three", 2);
    const std::vector<std::string> lines = log.Lines();
    REQUIRE(lines.size() == 2);
    CHECK(lines[0].size() == std::string("HH:MM:SS two").size());
    CHECK(lines[0][2] == ':');
    CHECK(lines[0][5] == ':');
    CHECK(lines[0].substr(8) == " two");
    CHECK(lines[1].substr(8) == " three");
}

TEST_CASE("McpActivityLog drops lines at the next append after the limit went down") {
    McpActivityLog log;
    for (int i = 0; i < 5; ++i) {
        log.Append(std::to_string(i), 5);
    }
    log.Append("5", 2);
    const std::vector<std::string> lines = log.Lines();
    REQUIRE(lines.size() == 2);
    CHECK(lines[0].substr(9) == "4");
    log.Append("6", 0);
    CHECK(log.Lines().empty());
}

TEST_CASE("McpActivityLog remembers the last client request") {
    McpActivityLog log;
    std::chrono::steady_clock::time_point last{std::chrono::seconds(7)};
    CHECK_FALSE(log.TryGetLastClientRequest(&last));
    CHECK(last == std::chrono::steady_clock::time_point{std::chrono::seconds(7)});
    CHECK(log.ClientRequestCount() == 0);

    const auto before = std::chrono::steady_clock::now();
    log.NoteClientRequest();
    const auto after = std::chrono::steady_clock::now();
    CHECK(log.ClientRequestCount() == 1);
    REQUIRE(log.TryGetLastClientRequest(&last));
    CHECK(last >= before);
    CHECK(last <= after);
    CHECK_FALSE(log.TryGetLastClientRequest(nullptr));
    CHECK(log.Lines().empty());
}

// Server workers write while the UI thread reads; the TSan lane runs this one too.
TEST_CASE("McpActivityLog takes lines and requests from several threads while another reads") {
    constexpr int kWriters = 4;
    constexpr int kEach = 500;
    constexpr std::size_t kMaxLines = 50;
    McpActivityLog log;
    std::atomic<bool> done{false};
    std::size_t mostLines = 0;
    std::thread reader([&]() {
        std::uint64_t seen = 0;
        while (!done.load()) {
            const std::size_t lines = log.Lines().size();
            mostLines = lines > mostLines ? lines : mostLines;
            const std::uint64_t count = log.ClientRequestCount();
            CHECK(count >= seen);
            seen = count;
            std::chrono::steady_clock::time_point last;
            log.TryGetLastClientRequest(&last);
        }
    });
    std::vector<std::thread> writers;
    for (int w = 0; w < kWriters; ++w) {
        writers.emplace_back([&log, w]() {
            for (int i = 0; i < kEach; ++i) {
                log.Append(std::to_string(w), kMaxLines);
                log.NoteClientRequest();
            }
        });
    }
    for (std::thread& writer : writers) {
        writer.join();
    }
    done.store(true);
    reader.join();
    CHECK(mostLines <= kMaxLines);
    CHECK(log.Lines().size() == kMaxLines);
    CHECK(log.ClientRequestCount() == static_cast<std::uint64_t>(kWriters) * kEach);
}
