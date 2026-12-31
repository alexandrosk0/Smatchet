#pragma once

// Reads back the BackendAuditTrail events one block of test code produced. The audit writer is async and FIFO: a
// sentinel line that reads back proves every line queued before it is on disk. Earlier cases can leave lines that land
// in this run's file, so only lines strictly between two sentinels are returned.

#include "BackendAuditTrail.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace smatchet_tests {

class AuditEventWindow {
  public:
    AuditEventWindow() : fromId_(Mark()) { opened_ = !ReadUntil(fromId_).empty(); }
    AuditEventWindow(const AuditEventWindow&) = delete;
    AuditEventWindow& operator=(const AuditEventWindow&) = delete;

    /// The failed results of `action` recorded since construction. `ok` is false when a sentinel never read back
    /// (2 s budget), so a missing line is never mistaken for an absent event.
    std::vector<nlohmann::json> FailedResults(const std::string& action, bool& ok) const {
        std::vector<nlohmann::json> failed;
        for (nlohmann::json& e : Rows(action, ok)) {
            if (e.value("phase", std::string()) == "result" && !e.value("success", true)) {
                failed.push_back(std::move(e));
            }
        }
        return failed;
    }

    /// Every row of `action` recorded since construction, as "<phase> <source> <caller>", with " failed" after a failed
    /// result; {"unread"} when a sentinel never read back.
    std::vector<std::string> Attributions(const std::string& action) const {
        bool ok = false;
        std::vector<std::string> lines;
        for (const nlohmann::json& e : Rows(action, ok)) {
            const std::string phase = e.value("phase", std::string());
            lines.push_back(phase + " " + e.value("source", std::string()) + " " + e.value("caller", std::string()) +
                            (phase == "result" && !e.value("success", false) ? " failed" : ""));
        }
        return ok ? lines : std::vector<std::string>{"unread"};
    }

    /// Whether a row of `action` recorded since construction holds `text` anywhere; true when a sentinel never read
    /// back.
    bool Holds(const std::string& action, const std::string& text) const {
        bool ok = false;
        const std::vector<nlohmann::json> rows = Rows(action, ok);
        return !ok || std::any_of(rows.begin(), rows.end(), [&text](const nlohmann::json& row) {
            return row.dump().find(text) != std::string::npos;
        });
    }

  private:
    std::vector<nlohmann::json> Rows(const std::string& action, bool& ok) const {
        std::vector<nlohmann::json> rows;
        const std::string toId = Mark();
        const std::vector<nlohmann::json> events = ReadUntil(toId);
        ok = opened_ && !events.empty();
        bool inside = false;
        for (const nlohmann::json& e : events) {
            const std::string op = e.value("operation_id", std::string());
            if (op == toId) {
                break;
            }
            if (inside && e.value("action", std::string()) == action) {
                rows.push_back(e);
            }
            inside = inside || op == fromId_;
        }
        return rows;
    }

    static std::string Mark() {
        const std::string id = BackendAuditTrail::MakeOperationId("audit-barrier");
        BackendAuditTrail::AppendResult("audit_barrier", "test", "barrier", id, true, "", nlohmann::json::object());
        return id;
    }
    /// The events read once `operationId` is among them; empty on timeout.
    static std::vector<nlohmann::json> ReadUntil(const std::string& operationId) {
        for (int attempt = 0; attempt < 200; ++attempt) {
            const std::vector<nlohmann::json> events =
                BackendAuditTrail::ReadRecentEvents(500).value_or(std::vector<nlohmann::json>{});
            for (const nlohmann::json& e : events) {
                if (e.value("operation_id", std::string()) == operationId) {
                    return events;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return {};
    }

    const std::string fromId_;
    bool opened_ = false;
};

} // namespace smatchet_tests
