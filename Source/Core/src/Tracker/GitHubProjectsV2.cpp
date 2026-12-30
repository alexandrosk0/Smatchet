#include "GitHubProjectsV2.h"

#include "GitHubClientHelpers.h" // ExtractGitHubErrorMessage
#include "StringUtil.h"
#include "GitHubIssueSearch.h" // BuildGitHubHeaders / ResolveGraphQlEndpoint / ExtractGraphQlErrors
#include "Json/BoundedJsonParse.h"
#include "TunableLimits.h"
#include "Logger.h"
#include "TrackerHttpClient.h"
#include "TrackerHttpPure.h" // RedactHttpBodyForLog
#include "TrackerHttpUtils.h"

#include <cpr/cpr.h>

#include <algorithm>
#include <string>

namespace smatchet {
namespace github {

namespace {

// GitHub reports a used-up GraphQL allowance as HTTP 200 with an errors[] entry. The type is RATE_LIMITED or
// RATE_LIMIT, and a secondary limit may have the message text only.
bool HasRateLimitError(const nlohmann::json& parsed, const std::string& messages) {
    const auto errors = parsed.find("errors");
    if (errors == parsed.end() || !errors->is_array()) {
        return false;
    }
    const bool typed = std::any_of(errors->begin(), errors->end(), [](const nlohmann::json& error) {
        if (!error.is_object()) {
            return false;
        }
        const auto type = error.find("type");
        return type != error.end() && type->is_string() &&
               (type->get_ref<const std::string&>() == "RATE_LIMITED" ||
                type->get_ref<const std::string&>() == "RATE_LIMIT");
    });
    if (typed) {
        return true;
    }
    const std::string text = ToLowerAsciiCopy(messages);
    return text.find("secondary rate limit") != std::string::npos ||
           text.find("rate limit exceeded") != std::string::npos ||
           text.find("rate limit already exceeded") != std::string::npos;
}

std::string GraphQlRequestBody(const char* document, const nlohmann::json& variables) {
    nlohmann::json body = nlohmann::json::object();
    body["query"] = document;
    body["variables"] = variables;
    return body.dump();
}

// The answer to a query or a mutation, parsed, or its failure classified.
Result<nlohmann::json, TrackerError> ReadGraphQlAnswer(const cpr::Response& resp, const char* what,
                                                       bool tolerateErrors) {
    using QueryResult = Result<nlohmann::json, TrackerError>;
    const std::string subject = std::string("GitHub ") + what;
    if (resp.status_code != 200) {
        const std::string msg =
            RedactHttpBodyForLog(ExtractGitHubErrorMessage(static_cast<int>(resp.status_code), resp.text));
        LOG_ERROR("%s: GraphQL HTTP %ld — %s", subject.c_str(), resp.status_code, msg.c_str());
        return QueryResult::Err(ClassifyRejectedTrackerResponse(resp, msg));
    }
    // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
    nlohmann::json parsed = smatchet::json_safe::ParseBoundedOrDiscarded(resp.text);
    if (parsed.is_discarded() || !parsed.is_object()) {
        return QueryResult::Err(TrackerErrorParse(subject + " GraphQL response was not a JSON object."));
    }
    const std::string gqlErrors = ExtractGraphQlErrors(parsed);
    // Shortened: it can reach a toast, and a broken proxy can answer with megabytes.
    const std::string shown = RedactHttpBodyForLog(gqlErrors);
    if (HasRateLimitError(parsed, gqlErrors)) {
        LOG_WARN("%s: GraphQL rate limit — %s", subject.c_str(), shown.c_str());
        return QueryResult::Err(TrackerErrorRateLimited(subject + " GraphQL rate limit: " + shown));
    }
    if (!gqlErrors.empty() && !tolerateErrors) {
        LOG_ERROR("%s: GraphQL errors — %s", subject.c_str(), shown.c_str());
        return QueryResult::Err(TrackerErrorInvalidRequest(subject + " GraphQL error: " + shown));
    }
    return QueryResult::Ok(std::move(parsed));
}

} // namespace

Result<nlohmann::json, TrackerError> RunGraphQlQuery(const std::string& baseUrl, const std::string& pat,
                                                     const char* document, const nlohmann::json& variables,
                                                     const char* what, bool tolerateErrors,
                                                     const std::function<bool()>& shouldCancel) {
    /* PILLAR2_WORKER_ONLY */ // est-latency: 15000ms
    const cpr::Response resp =
        TrackerPostQueryLogged("GitHubClient", ResolveGraphQlEndpoint(baseUrl), BuildGitHubHeaders(pat),
                               GraphQlRequestBody(document, variables), shouldCancel);
    if (resp.status_code != 200 && shouldCancel && shouldCancel()) {
        return Result<nlohmann::json, TrackerError>::Err(TrackerErrorCancelled());
    }
    return ReadGraphQlAnswer(resp, what, tolerateErrors);
}

Result<ProjectV2Catalog, TrackerError> FetchProjectV2Catalog(const std::string& baseUrl, const std::string& pat,
                                                             const std::string& owner, int projectNumber,
                                                             const std::function<bool()>& shouldCancel) {
    using CatalogResult = Result<ProjectV2Catalog, TrackerError>;
    nlohmann::json variables = nlohmann::json::object();
    variables["owner"] = owner;
    variables["number"] = projectNumber;
    // tolerateErrors: the dual org/user query yields an errors[] entry for the
    // owner kind that doesn't match this login even on success.
    auto response = RunGraphQlQuery(baseUrl, pat, ProjectV2FieldsQueryDocument(), variables, "projectV2",
                                    /*tolerateErrors=*/true, shouldCancel);
    if (!response) {
        return CatalogResult::Err(response.error());
    }
    auto parsed = ParseProjectV2Catalog(response.value());
    if (!parsed) {
        const std::string gqlErrors = ExtractGraphQlErrors(response.value());
        TrackerError error = parsed.error();
        if (!gqlErrors.empty()) {
            error.Detail += " (GraphQL: " + gqlErrors + ")";
        }
        LOG_WARN("GitHubProjectsV2: catalog fetch for %s/#%d failed — %s", owner.c_str(), projectNumber,
                 error.Detail.c_str());
        return CatalogResult::Err(std::move(error));
    }
    LOG_INFO("GitHubProjectsV2: catalog for '%s' — %zu representable field(s).", parsed.value().ProjectTitle.c_str(),
             parsed.value().Fields.size());
    return CatalogResult::Ok(std::move(parsed.value()));
}

// SMATCHET_DEVIATION(rule=duplication; reason=definition signature repeats its declaration in GitHubProjectsV2.h; owner=tracker; revisit=never)
Result<std::map<std::string, std::vector<std::pair<std::string, std::string>>>, TrackerError>
FetchProjectV2ItemValues(const std::string& baseUrl, const std::string& pat, const std::string& projectNodeId,
                         const std::vector<TrackerField>& catalogFields, std::string* outWarning,
                         const std::vector<std::string>& wantedKeys, const std::function<bool()>& shouldCancel) {
    using ValuesResult = Result<std::map<std::string, std::vector<std::pair<std::string, std::string>>>, TrackerError>;
    constexpr int kPerPage = 100;
    const int kMaxPages =
        smatchet::limits::Get().GitHubProjectsV2MaxPages; // boards past the cap get a truncation warning
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> out;
    std::string cursor;
    for (int page = 1; page <= kMaxPages; ++page) {
        if (shouldCancel && shouldCancel()) {
            return ValuesResult::Err(TrackerErrorCancelled());
        }
        nlohmann::json variables = nlohmann::json::object();
        variables["project"] = projectNodeId;
        variables["first"] = kPerPage;
        if (cursor.empty()) {
            variables["after"] = nullptr;
        } else {
            variables["after"] = cursor;
        }
        auto response = RunGraphQlQuery(baseUrl, pat, ProjectV2ItemsQueryDocument(), variables, "projectV2",
                                        /*tolerateErrors=*/false, shouldCancel);
        if (!response) {
            return ValuesResult::Err(response.error());
        }
        auto parsed = ParseProjectV2ItemsPage(response.value(), catalogFields);
        if (!parsed) {
            return ValuesResult::Err(TrackerErrorParse(parsed.error()));
        }
        for (auto& item : parsed.value().Items) {
            out[item.TicketKey] = std::move(item.Values);
        }
        const bool allFound =
            !wantedKeys.empty() && std::all_of(wantedKeys.begin(), wantedKeys.end(),
                                               [&out](const std::string& key) { return out.count(key) != 0; });
        if (allFound || !parsed.value().HasNext) {
            return ValuesResult::Ok(std::move(out));
        }
        cursor = parsed.value().EndCursor;
    }
    if (outWarning != nullptr) {
        *outWarning = "GitHub project has more items than the " + std::to_string(kMaxPages * kPerPage) +
                      "-item cap; project-field columns beyond the cap are blank this sync.";
    }
    LOG_WARN("GitHubProjectsV2: item-values pagination hit the %d-page cap.", kMaxPages);
    return ValuesResult::Ok(std::move(out));
}

Result<std::string, TrackerError> ResolveProjectV2ItemId(const std::string& baseUrl, const std::string& pat,
                                                         const std::string& owner, const std::string& repo,
                                                         long long issueNumber, const std::string& projectNodeId) {
    using ItemResult = Result<std::string, TrackerError>;
    nlohmann::json variables = nlohmann::json::object();
    variables["owner"] = owner;
    variables["repo"] = repo;
    variables["number"] = issueNumber;
    auto response = RunGraphQlQuery(baseUrl, pat, ProjectV2ItemForIssueQueryDocument(), variables, "projectV2",
                                    /*tolerateErrors=*/false);
    if (!response) {
        return ItemResult::Err(response.error());
    }
    auto parsed = ParseProjectV2ItemIdForProject(response.value(), projectNodeId);
    if (!parsed) {
        return ItemResult::Err(TrackerErrorParse(parsed.error()));
    }
    return ItemResult::Ok(std::move(parsed.value()));
}

TrackerError UpdateProjectV2FieldValue(const std::string& baseUrl, const std::string& pat,
                                       const std::string& projectNodeId, const std::string& itemNodeId,
                                       const std::string& fieldNodeId, const nlohmann::json& valueOrNull) {
    nlohmann::json variables = nlohmann::json::object();
    variables["project"] = projectNodeId;
    variables["item"] = itemNodeId;
    variables["field"] = fieldNodeId;
    const bool clear = valueOrNull.is_null();
    if (!clear) {
        variables["value"] = valueOrNull;
    }
    const char* const document =
        clear ? ProjectV2ClearFieldValueMutationDocument() : ProjectV2UpdateFieldValueMutationDocument();
    /* PILLAR2_WORKER_ONLY */ // est-latency: 15000ms
    const cpr::Response resp = TrackerPostLogged("GitHubClient", ResolveGraphQlEndpoint(baseUrl),
                                                 BuildGitHubHeaders(pat), GraphQlRequestBody(document, variables));
    if (resp.status_code == 200) {
        TrackerError lost = ClassifyTrackerResponse(resp).Error;
        if (lost.IsTransport()) {
            return lost; // cut off, so whether GitHub took the value is unknown; setting it again is harmless
        }
    }
    const auto response = ReadGraphQlAnswer(resp, "projectV2", /*tolerateErrors=*/false);
    if (!response) {
        return response.error();
    }
    return TrackerError::Ok();
}

} // namespace github
} // namespace smatchet
