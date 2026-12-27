#pragma once

#include "AiErrorRedact.h"
#include "AiTypes.h"
#include "CappedHttpRequest.h"
#include "NetworkUsageTracker.h"

#include <cpr/cpr.h>

#include <string>

/// The GET behind a provider's connection test: no redirects, so the key stays with the configured host, and a
/// bounded answer.
inline cpr::Response SendAiProbeGet(const std::string& url, const cpr::Header& headers, const AiClientConfig& cfg) {
    const cpr::Response response = SendWithAnswerLimit([&](const cpr::WriteCallback& writeCb) {
        return cpr::Get(cpr::Url{url}, headers, cpr::Redirect{smatchet::ai::pure::kAiFollowRedirects, false},
                        cpr::ConnectTimeout{cfg.ConnectTimeoutMs}, cpr::Timeout{cfg.TotalTimeoutMs}, writeCb);
    });
    NetworkUsageTracker::Instance().Record(HttpTrafficKind::Ai, NetworkUsageTracker::kEstimatedGetUploadBytes,
                                           response);
    return response;
}
