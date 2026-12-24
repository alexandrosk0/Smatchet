#include "MergeWatchNotifyPure.h"

#include "Json/BoundedJsonParse.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <set>
#include <string>

// Byte-identical lift of SmatchetMergeWatchNotifyServer.cpp's request-validation pipeline
// (see the header comment for the extraction rationale). The helpers stay file-local; the
// shell (and tests) consume only PlanMergeWatchNotify.
namespace {

// Per Phase 4a's NOTIFY_STATES set in scripts/dev/merge-watcher.py.
// Server-side allow-list — reject any other state string so a compromised
// (or buggy) caller can't inject arbitrary toast text under an arbitrary
// state label.
const std::set<std::string>& KnownStates() {
    static const std::set<std::string> s = {
        "CI_FAIL", "GH_API_DOWN", "PR_CLOSED_OR_MERGED", "PAGINATION_OVERFLOW", "TIMEOUT", "TRIAGE_BUDGET_EXHAUSTED",
    };
    return s;
}

// Cap message length so a runaway payload can't flood the toast surface OR
// the dispatcher queue. 500 chars matches the per-line cap in
// SmatchetToastManager::Render's wrap path.
constexpr std::size_t kMaxMessageBytes = 500;

// Strip control characters (< 0x20 except \t \r \n) — ImGui renders text
// verbatim + control chars can hose layout. Doesn't escape HTML / markdown
// because ToastManager doesn't render either.
std::string SanitizeText(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (uc < 0x20 && uc != '\t' && uc != '\n' && uc != '\r') {
            out.push_back('?');
        } else {
            out.push_back(c);
        }
    }
    if (out.size() > kMaxMessageBytes) {
        out.resize(kMaxMessageBytes);
        out.append("...");
    }
    return out;
}

ToastType TypeForState(const std::string& state) {
    if (state == "CI_FAIL" || state == "PAGINATION_OVERFLOW" || state == "TRIAGE_BUDGET_EXHAUSTED") {
        return ToastType::Error;
    }
    if (state == "PR_CLOSED_OR_MERGED") {
        return ToastType::Success;
    }
    return ToastType::Warning;
}

} // namespace

namespace MergeWatchNotifyPure {

bool IsMergeWatchNotifyOptedIn(const std::string& envValue) {
    std::string value;
    for (const char ch : envValue) {
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            continue;
        }
        value.push_back(ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch);
    }
    return value == "1" || value == "true" || value == "yes" || value == "on";
}

bool IsLocalToolRequest(const std::string& hostHeader, const std::string& originHeader) {
    if (!originHeader.empty()) {
        return false; // only a browser sends Origin; curl and scripts do not
    }
    std::string host;
    for (const char ch : hostHeader) {
        host.push_back(ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch);
    }
    static const char* const kLoopbackNames[] = {"127.0.0.1", "localhost", "[::1]"};
    for (const char* name : kLoopbackNames) {
        const std::string loopback(name);
        if (host == loopback) {
            return true;
        }
        // "<name>:<port>": digits only after the colon, at least one.
        if (host.size() > loopback.size() + 1 && host.compare(0, loopback.size(), loopback) == 0 &&
            host[loopback.size()] == ':') {
            bool digits = true;
            for (std::size_t i = loopback.size() + 1; i < host.size(); ++i) {
                digits = digits && host[i] >= '0' && host[i] <= '9';
            }
            if (digits) {
                return true;
            }
        }
    }
    return false;
}

NotifyPlan PlanMergeWatchNotify(const std::string& body) {
    NotifyPlan plan;
    // Pillar 3: depth/node-bounded parse + validate before any toast dispatch. The
    // request body is attacker-controlled (localhost POST), so ParseBounded guards
    // against a hostile / oversized payload. It never throws; failure is a non-empty
    // parseErr holding a stable, input-free message (safe to embed in the response).
    std::string parseErr;
    nlohmann::json j = smatchet::json_safe::ParseBounded(body, parseErr);
    if (!parseErr.empty()) {
        plan.HttpStatus = 400;
        plan.ResponseBody = std::string("{\"error\":\"bad JSON: ") + parseErr + "\"}";
        return plan;
    }
    if (!j.is_object() || !j.contains("pr") || !j.contains("state") || !j.contains("message")) {
        plan.HttpStatus = 400;
        plan.ResponseBody = "{\"error\":\"missing required field (pr / state / message)\"}";
        return plan;
    }
    if (!j["pr"].is_number_integer() || !j["state"].is_string() || !j["message"].is_string()) {
        plan.HttpStatus = 400;
        plan.ResponseBody = "{\"error\":\"field type mismatch\"}";
        return plan;
    }
    // nlohmann's get<int>() is an unchecked static_cast — an out-of-range JSON integer would
    // truncate (implementation-defined) into the toast title. Read wide, bound, then narrow
    // (CR finding on this extraction; same idiom as ParseSemanticVersion's stoll+range gate).
    const std::int64_t prWide = j["pr"].get<std::int64_t>();
    if (prWide < static_cast<std::int64_t>((std::numeric_limits<int>::min)()) ||
        prWide > static_cast<std::int64_t>((std::numeric_limits<int>::max)())) {
        plan.HttpStatus = 400;
        plan.ResponseBody = "{\"error\":\"field type mismatch\"}";
        return plan;
    }
    const int pr = static_cast<int>(prWide);
    const std::string state = j["state"].get<std::string>();
    const std::string rawMessage = j["message"].get<std::string>();
    if (KnownStates().find(state) == KnownStates().end()) {
        // Derive the allowed list from KnownStates() so the error text can't drift from the
        // actual allow-list (CR nitpick on this extraction). std::set iteration = sorted.
        std::string allowed;
        for (const std::string& s : KnownStates()) {
            if (!allowed.empty()) {
                allowed += ", ";
            }
            allowed += s;
        }
        plan.HttpStatus = 400;
        plan.ResponseBody = "{\"error\":\"unknown state (allowed: " + allowed + ")\"}";
        return plan;
    }
    plan.Ok = true;
    plan.HttpStatus = 200;
    plan.ResponseBody = "{\"ok\":true}";
    plan.Message = SanitizeText(rawMessage);
    plan.Type = TypeForState(state);
    plan.Title = std::string("Smatchet watcher · PR #") + std::to_string(pr) + " · " + state;
    return plan;
}

} // namespace MergeWatchNotifyPure
