#include "LinearGraphQl.h"

#include "Json/BoundedJsonParse.h"
#include "LinearIssueSearch.h"
#include "LinearMutationPure.h" // LinearResponseErrorKind
#include "Logger.h"
#include "StringUtil.h"
#include "TrackerHttpClient.h"
#include "TrackerHttpPure.h" // RedactHttpBodyForLog
#include "TrackerHttpUtils.h"

#include <map>
#include <utility>

namespace smatchet {
namespace linear {

namespace {

// Logs the rate-limit and complexity headers at DEBUG. The parser wants lower-case names, which cpr does not give.
void LogRateLimitHeaders(const cpr::Header& headers) {
    std::map<std::string, std::string> lowered;
    for (const auto& header : headers) {
        lowered[ToLowerAsciiCopy(header.first)] = header.second;
    }
    const LinearRateLimit rl = ParseLinearRateLimitHeaders(lowered);
    if (!rl.Present()) {
        return;
    }
    LOG_DEBUG("LinearGraphQl: rate-limit requests=%ld/%ld reset=%lld complexity=%ld/%ld cost=%ld", rl.RequestsRemaining,
              rl.RequestsLimit, static_cast<long long>(rl.RequestsResetUnixSec), rl.ComplexityRemaining,
              rl.ComplexityLimit, rl.Complexity);
}

} // namespace

TrackerError ClassifyLinearFailure(const cpr::Response& response, const nlohmann::json& parsed) {
    const int status = static_cast<int>(response.status_code);
    if (status <= 0) {
        return ClassifyRejectedTrackerResponse(response, DescribeRejectedResponse("Linear request", response));
    }
    std::string message;
    if (!LinearResponseHasErrors(parsed, message)) {
        message = status == 200 ? "Linear returned invalid JSON" : "HTTP " + std::to_string(status);
    }
    message = RedactHttpBodyForLog(message); // Linear's own text: no reflected key, bounded length
    TrackerErrorKind named = LinearErrorsKind(parsed);
    if (named == TrackerErrorKind::None) {
        const TrackerErrorKind kind = LinearResponseErrorKind(parsed);
        // An HTTP status that names the failure itself is better than the InvalidRequest any `errors` give.
        named = kind == TrackerErrorKind::InvalidRequest && status != 200 ? TrackerErrorKind::None : kind;
    }
    if (named != TrackerErrorKind::None) {
        return MakeTrackerError(named, std::move(message), status);
    }
    if (status == 200 && parsed.is_discarded()) {
        return TrackerErrorParse(std::move(message));
    }
    return ClassifyRejectedTrackerResponse(response, message);
}

Result<nlohmann::json, TrackerError> PostLinearQuery(const LinearRequestAuth& auth, const std::string& document,
                                                     const nlohmann::json& variables,
                                                     const std::function<bool()>& cancelled) {
    using QueryResult = Result<nlohmann::json, TrackerError>;
    /* PILLAR2_WORKER_ONLY */ // est-latency: 15000ms
    const cpr::Response resp = TrackerPostQueryLogged("LinearClient", auth.ApiUrl, BuildLinearHeaders(auth.ApiKey),
                                                      BuildGraphQLBody(document, variables), cancelled);
    if (resp.status_code != 200 && cancelled && cancelled()) {
        return QueryResult::Err(TrackerErrorCancelled());
    }
    LogRateLimitHeaders(resp.header);
    // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
    nlohmann::json parsed = smatchet::json_safe::ParseBoundedOrDiscarded(resp.text);
    std::string errors;
    if (resp.status_code != 200 || parsed.is_discarded() || LinearResponseHasErrors(parsed, errors)) {
        return QueryResult::Err(ClassifyLinearFailure(resp, parsed));
    }
    if (parsed.is_object()) {
        const nlohmann::json::iterator data = parsed.find("data");
        if (data != parsed.end() && data->is_object()) {
            return QueryResult::Ok(std::move(*data));
        }
    }
    return QueryResult::Ok(nlohmann::json::object());
}

Result<nlohmann::json, TrackerError> PostLinearObjectQuery(const LinearRequestAuth& auth, const std::string& document,
                                                           const nlohmann::json& variables, const char* key,
                                                           const std::function<bool()>& cancelled) {
    using ObjectResult = Result<nlohmann::json, TrackerError>;
    ObjectResult reply = PostLinearQuery(auth, document, variables, cancelled);
    if (!reply) {
        return reply;
    }
    const nlohmann::json::iterator object = reply.value().find(key);
    if (object == reply.value().end() || !object->is_object()) {
        return ObjectResult::Err(TrackerErrorParse(std::string("Linear GraphQL response missing data.") + key));
    }
    return ObjectResult::Ok(std::move(*object));
}

} // namespace linear
} // namespace smatchet
