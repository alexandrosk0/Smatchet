#include "LinearGraphQl.h"

#include "Json/BoundedJsonParse.h"
#include "LinearIssueSearch.h"
#include "LinearMutationPure.h" // LinearResponseErrorKind
#include "Logger.h"
#include "StringUtil.h"
#include "TrackerHttpClient.h"
#include "TrackerHttpPure.h" // RedactHttpBodyForLog
#include "TrackerHttpUtils.h"

#include <algorithm>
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

// True when a 200 with `errors` says the mutation did not run: Linear blames the input, or the reply has no `data`,
// which GraphQL sends only when nothing was executed. Any other error may come from after the write.
bool MutationWasRefused(const nlohmann::json& parsed) {
    if (!parsed.is_object()) {
        return false;
    }
    const nlohmann::json::const_iterator errors = parsed.find("errors");
    if (errors == parsed.end() || !errors->is_array() || errors->empty()) {
        return false;
    }
    if (parsed.find("data") == parsed.end()) {
        return true;
    }
    return std::all_of(errors->begin(), errors->end(), [](const nlohmann::json& error) {
        if (!error.is_object()) {
            return false;
        }
        const nlohmann::json::const_iterator extensions = error.find("extensions");
        if (extensions == error.end() || !extensions->is_object()) {
            return false;
        }
        const nlohmann::json::const_iterator userError = extensions->find("userError");
        return userError != extensions->end() && userError->is_boolean() && userError->get<bool>();
    });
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

Result<nlohmann::json, TrackerError> PostLinearMutation(const LinearRequestAuth& auth, const std::string& document,
                                                        const nlohmann::json& variables, const char* mutationName) {
    using MutationResult = Result<nlohmann::json, TrackerError>;
    /* PILLAR2_WORKER_ONLY */ // est-latency: 15000ms
    const cpr::Response resp = TrackerPostLogged("LinearClient", auth.ApiUrl, BuildLinearHeaders(auth.ApiKey),
                                                 BuildGraphQLBody(document, variables));
    LogRateLimitHeaders(resp.header);
    // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
    nlohmann::json parsed = smatchet::json_safe::ParseBoundedOrDiscarded(resp.text);
    nlohmann::json unusedIssue;
    if (resp.status_code == 200 && ParseMutationSucceeded(parsed, mutationName, unusedIssue)) {
        return MutationResult::Ok(std::move(parsed["data"][mutationName])); // its `errors` are about a reply field
    }
    std::string errors;
    if (resp.status_code != 200 || parsed.is_discarded() || LinearResponseHasErrors(parsed, errors)) {
        TrackerError error = ClassifyLinearFailure(resp, parsed);
        const bool started = parsed.is_object() && parsed.contains("data") && parsed["data"].is_object();
        const bool open = error.Kind == TrackerErrorKind::InvalidRequest || (started && error.ProvablyNotApplied());
        const bool unclear = resp.status_code == 200 && open && !MutationWasRefused(parsed);
        const bool answered = HasMutationPayload(parsed, mutationName) && !MutationSaysFailed(parsed, mutationName);
        const bool ran = error.ProvablyNotApplied() && (answered || LinearErrorFollowsMutation(parsed, mutationName));
        if (unclear || ran) {
            // A rate limit passes, so it stays retryable, but not as proof that nothing was written.
            error.Kind =
                error.Kind == TrackerErrorKind::RateLimited ? TrackerErrorKind::ServerError : TrackerErrorKind::Unknown;
        }
        return MutationResult::Err(std::move(error));
    }
    if (MutationSaysFailed(parsed, mutationName)) {
        return MutationResult::Err(
            TrackerErrorInvalidRequest(std::string("Linear ") + mutationName + " returned success=false"));
    }
    return MutationResult::Err(TrackerErrorParse(std::string("Linear did not say whether ") + mutationName + " ran"));
}

TrackerError ReadIssuePages(const LinearRequestAuth& auth, const std::string& document, const std::string& identifier,
                            const char* what, int maxPages,
                            const std::function<bool(const nlohmann::json& data, std::string& cursor)>& takePage) {
    nlohmann::json variables = nlohmann::json::object();
    variables["id"] = identifier;
    for (int page = 0; page < maxPages; ++page) {
        const Result<nlohmann::json, TrackerError> answer = PostLinearQuery(auth, document, variables);
        if (!answer) {
            LOG_ERROR("Linear: reading the %s of %s failed — %s", what, identifier.c_str(),
                      answer.error().Detail.c_str());
            return answer.error();
        }
        std::string cursor;
        if (!takePage(answer.value(), cursor)) {
            return TrackerErrorParse(std::string("Linear's list of the ") + what + " of " + identifier +
                                     " is unreadable.");
        }
        if (cursor.empty()) {
            return TrackerError::Ok();
        }
        variables["after"] = cursor;
    }
    return TrackerErrorParse(identifier + " has more " + what + " than can be read.");
}

Result<std::string, TrackerError> ResolveIssueUuid(const LinearRequestAuth& auth, const std::string& identifier) {
    nlohmann::json variables = nlohmann::json::object();
    variables["id"] = identifier;
    const Result<nlohmann::json, TrackerError> answer = PostLinearQuery(auth, ResolveIssueQueryDocument(), variables);
    TrackerError error;
    if (answer) {
        std::string uuid = ParseResolvedIssueUuid(nlohmann::json{{"data", answer.value()}}, identifier, error.Detail);
        if (!uuid.empty()) {
            return Result<std::string, TrackerError>::Ok(std::move(uuid));
        }
        error.Kind = TrackerErrorKind::InvalidRequest;
    } else {
        error = answer.error();
    }
    error.RequestNotSent = true;
    return Result<std::string, TrackerError>::Err(std::move(error));
}

} // namespace linear
} // namespace smatchet
