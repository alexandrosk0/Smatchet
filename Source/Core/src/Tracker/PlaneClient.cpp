#include "PlaneClient.h"
#include "Tracker/TrackerHttpPure.h"
#include "PlaneClient_Internal.h"

#include "CacheBackendKeyPure.h"
#include "Json/BoundedJsonParse.h"
#include "Logger.h"
#include "PlaneIssueMappingPure.h"
#include "StringUtil.h"
#include "TrackerHttpClient.h"
#include "TrackerHttpUtils.h"

#include <nlohmann/json.hpp>
#include <cpr/cpr.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <utility>

namespace smatchet {
namespace plane_detail {

void TrimAsciiWs(std::string& s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())) != 0) {
        s.erase(0, 1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())) != 0) {
        s.pop_back();
    }
}

void ParseHttpAuthority(const std::string& base, size_t hostStart, size_t hostEnd, std::string& outHostLower,
                        std::string& outPortSuffix) {
    const std::string auth = base.substr(hostStart, hostEnd - hostStart);
    outPortSuffix.clear();
    outHostLower = auth;
    const size_t colon = auth.find(':');
    if (colon != std::string::npos) {
        outHostLower = auth.substr(0, colon);
        outPortSuffix = auth.substr(colon);
    }
    std::transform(outHostLower.begin(), outHostLower.end(), outHostLower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
}

std::string MapPlaneCloudHostToApi(std::string base) {
    TrimAsciiWs(base);
    while (!base.empty() && (base.back() == '/' || base.back() == '\\')) {
        base.pop_back();
    }
    const auto scheme = base.find("://");
    if (scheme == std::string::npos) {
        return base;
    }
    const size_t hostStart = scheme + 3;
    size_t hostEnd = base.find('/', hostStart);
    if (hostEnd == std::string::npos) {
        hostEnd = base.size();
    }
    std::string hostLower;
    std::string portSuffix;
    ParseHttpAuthority(base, hostStart, hostEnd, hostLower, portSuffix);
    const std::string schemePrefix = base.substr(0, hostStart); // "https://"
    if (hostLower == "app.plane.so") {
        return schemePrefix + std::string("api.plane.so") + portSuffix;
    }
    if (hostLower == "api.plane.so") {
        return schemePrefix + std::string("api.plane.so") + portSuffix;
    }
    return base;
}

std::string JsonFieldToString(const nlohmann::json& obj, const char* key) {
    if (!obj.is_object() || !obj.contains(key) || obj[key].is_null())
        return {};
    const auto& v = obj[key];
    if (v.is_string())
        return v.get<std::string>();
    if (v.is_number_integer())
        return std::to_string(v.get<int64_t>());
    if (v.is_number_float())
        return std::to_string(v.get<double>());
    if (v.is_boolean())
        return v.get<bool>() ? "true" : "false";
    return v.dump(); // fallback: JSON serialization
}

std::string NormalizePlaneApiBase(const std::string& base) {
    // The API key rides on every request: never send it unencrypted to a host that is not this machine.
    // First, so an address without a scheme gets one before the cloud host is looked for behind it.
    return MapPlaneCloudHostToApi(TrackerHttpPure::UpgradeCleartextBase(base));
}

bool ResolvePlaneProject(const std::string& planeApi, const TrackerConfig& cfg, const std::string& projectKey,
                         const cpr::Header& headers, std::string& outId, std::string& outIdentifier,
                         std::string* outError, TrackerError* outClassified, const std::function<bool()>& cancelled) {
    const std::string projectsUrl = planeApi + "/api/v1/workspaces/" + cfg.PlaneWorkspaceSlug + "/projects/";
    std::string available;
    // The first project whose display name is `projectKey`: used only when no UUID or identifier matches.
    std::string namedId;
    std::string namedIdentifier;
    // The Plane cursor-pagination loop is the uniform tracker idiom; the per-page bodies differ, so a
    // shared callback helper across independent fetches is not worth the coupling.
    // SMATCHET_DEVIATION(rule=duplication; reason=Plane cursor-pagination idiom; owner=tracker-backend; revisit=2027-07-15)
    std::string cursor;
    // Follow Plane's cursor pagination so a project on a later page still resolves (DR25).
    // The page cap bounds a misbehaving cursor that never terminates.
    for (int page = 0; page < 100; ++page) {
        cpr::Parameters params;
        params.Add({"per_page", "100"});
        if (!cursor.empty()) {
            params.Add({"cursor", cursor});
        }
        auto response = TrackerGetLogged("PlaneClient", projectsUrl, headers, params, cancelled);
        if (response.status_code != 200) {
            const std::string err = "Plane API error " + std::to_string(response.status_code) + " resolving project '" +
                                    projectKey + "': " + RedactHttpBodyForLog(response.text).substr(0, 300);
            if (outError)
                *outError = err;
            if (outClassified)
                // Never Ok on this failure branch, even for a 2xx-other (#1785); keeps a rate limit's kind.
                *outClassified = ClassifyRejectedTrackerResponse(response, err);
            return false;
        }

        // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
        const nlohmann::json j = smatchet::json_safe::ParseBoundedOrDiscarded(StripUtf8BomCopy(response.text));
        if (j.is_discarded()) {
            const std::string err =
                "Plane project list returned invalid JSON while resolving project '" + projectKey + "'.";
            if (outError)
                *outError = err;
            if (outClassified)
                *outClassified = TrackerErrorParse(err);
            return false;
        }

        const auto projects = (j.is_object() && j.contains("results")) ? j["results"] : j;
        if (!projects.is_array()) {
            const std::string err =
                "Plane project list response has no results array while resolving project '" + projectKey + "'.";
            if (outError)
                *outError = err;
            if (outClassified)
                *outClassified = TrackerErrorParse(err);
            return false;
        }

        for (const auto& p : projects) {
            const std::string id = JsonFieldToString(p, "id");
            const std::string identifier = JsonFieldToString(p, "identifier");
            const std::string name = JsonFieldToString(p, "name");
            if (id == projectKey || identifier == projectKey) {
                outId = id;
                outIdentifier = identifier;
                return true;
            }
            if (namedId.empty() && name == projectKey) {
                namedId = id;
                namedIdentifier = identifier;
            }
            if (available.size() < 220) {
                if (!available.empty())
                    available += ", ";
                available += identifier.empty() ? name : identifier;
            }
        }

        cursor = smatchet::plane::NextPaginationCursor(j);
        if (cursor.empty()) {
            break;
        }
    }

    if (!namedId.empty()) {
        outId = namedId;
        outIdentifier = namedIdentifier;
        return true;
    }

    const std::string err = "Plane project '" + projectKey + "' was not found in workspace '" + cfg.PlaneWorkspaceSlug +
                            "'. Available project identifiers/names: " + available;
    if (outError)
        *outError = err;
    if (outClassified)
        *outClassified = TrackerErrorNotFound(err, 0); // lookup miss, not an HTTP 404
    return false;
}

} // namespace plane_detail
} // namespace smatchet

ITrackerIssueReader& PlaneClient::Reader() { return *this; }
ITrackerConnectivity& PlaneClient::Connectivity() { return *this; }
ITrackerFieldCatalog* PlaneClient::FieldCatalog() { return this; }
ITrackerIssueMutations* PlaneClient::Mutations() { return this; }
ITrackerCollaboration* PlaneClient::Collaboration() { return this; }
ITrackerActivity* PlaneClient::Activity() { return this; }

PlaneClient::PlaneClient() {}

PlaneClient::PlaneClient(const TrackerConfig& cfg)
    : siteKey_(smatchet::cache_keys::ResolvePaneCacheKey(cfg, "Plane")) {}

PlaneClient::~PlaneClient() {}

TrackerError PlaneClient::CheckSite(const TrackerConfig& cfg) const {
    if (siteKey_.empty() || smatchet::cache_keys::ConfigNamesCacheKeySite(cfg, siteKey_)) {
        return TrackerError::Ok();
    }
    LOG_WARN("PlaneClient: request for '%s' not sent: the configuration names another workspace.",
             smatchet::cache_keys::DescribeCacheBackendKey(siteKey_).c_str());
    TrackerError other = TrackerErrorTransport("The configured Plane workspace has changed; nothing was sent.");
    other.RequestNotSent = true;
    return other;
}

TrackerError PlaneClient::ProjectNotKnownYet(const std::string& issueKey) {
    TrackerError error = TrackerErrorInvalidRequest("Plane issue " + issueKey +
                                                    " has no key that names its project. Open a view that names it.");
    error.RequestNotSent = true;
    error.WaitsForSetup = true;
    return error;
}

Result<PlaneClient::ProjectRef, TrackerError> PlaneClient::ResolveProject(const TrackerConfig& cfg,
                                                                          const std::string& projectKey,
                                                                          const CancelCallback& shouldCancel) {
    using ProjectResult = Result<ProjectRef, TrackerError>;
    TrackerError error = CheckSite(cfg);
    if (error.IsOk() && projectKey.empty()) {
        error = TrackerErrorInvalidRequest("No Plane project was given; nothing was sent.");
    }
    if (!error.IsOk()) {
        error.RequestNotSent = true;
        return ProjectResult::Err(std::move(error));
    }
    {
        std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
        const auto known = projectRefs_.find(projectKey);
        if (known != projectRefs_.end()) {
            return ProjectResult::Ok(known->second);
        }
    }
    cpr::Header headers;
    for (const auto& pair : BuildPlaneHeaders(cfg)) {
        headers[pair.first] = pair.second;
    }
    ProjectRef project;
    if (!smatchet::plane_detail::ResolvePlaneProject(smatchet::plane_detail::NormalizePlaneApiBase(cfg.PlaneUrl), cfg,
                                                     projectKey, headers, project.Id, project.Identifier, nullptr,
                                                     &error, CancelCheckOr(shouldCancel))) {
        error.RequestNotSent = true;
        return ProjectResult::Err(std::move(error));
    }
    std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
    projectRefs_[projectKey] = project;
    return ProjectResult::Ok(std::move(project));
}

std::function<bool()> PlaneClient::CancelCheckOr(const CancelCallback& shouldCancel) const {
    std::function<bool()> shutdown = CancelCheck();
    if (!shouldCancel) {
        return shutdown;
    }
    return [shutdown, &shouldCancel]() { return shouldCancel() || (shutdown && shutdown()); };
}

bool PlaneClient::ListsAreOf(const std::string& projectKey) const {
    std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
    if (projectKey.empty() || listsProject_.Id.empty()) {
        return false;
    }
    return projectKey == listsProject_.Id || projectKey == listsProject_.Identifier || projectKey == listsAskedFor_;
}

std::unordered_map<std::string, std::string> PlaneClient::BuildPlaneHeaders(const TrackerConfig& cfg) {
    return {{"Accept", "application/json"}, {"Content-Type", "application/json"}, {"x-api-key", cfg.PlaneApiKey}};
}
