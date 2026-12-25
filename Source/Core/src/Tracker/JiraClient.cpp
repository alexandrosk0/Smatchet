#include "JiraClient.h"

#include "CacheBackendKeyPure.h"
#include "JiraBackendInstancesPure.h"
#include "TimeNowPure.h"

#include "Json/BoundedJsonParse.h"
#include "JqlProjectScope.h"
#include "Logger.h"
#include "TrackerHttpClient.h"
#include "TrackerHttpUtils.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>

ITrackerIssueReader& JiraClient::Reader() { return *this; }
ITrackerConnectivity& JiraClient::Connectivity() { return *this; }
ITrackerFieldCatalog* JiraClient::FieldCatalog() { return this; }
ITrackerIssueMutations* JiraClient::Mutations() { return this; }
ITrackerCollaboration* JiraClient::Collaboration() { return this; }
ITrackerActivity* JiraClient::Activity() { return this; }

std::string JiraClient::ExtractProjectFromQuery(const std::string& query) const {
    return JqlProjectScope::ExtractSingleProject(query);
}

TrackerReachabilityProbeResult JiraClient::ProbeReachability(const TrackerConfig& callerCfg) {
    TrackerReachabilityProbeResult out;
    TrackerConfig siteCfg;
    TrackerError siteError;
    const TrackerConfig& cfg = SiteConfig(callerCfg, siteCfg, siteError);
    if (!siteError.IsOk()) {
        // A settings problem, like a missing token: the site was not asked, so it must not read as "offline".
        out.Kind = TrackerReachabilityProbeKind::ReachableAuthOrConfigError;
        out.Diagnostic = siteError.Detail;
        return out;
    }
    std::string authErr;
    if (!EnsureTrackerAuthConfig(cfg, authErr)) {
        out.Kind = TrackerReachabilityProbeKind::ReachableAuthOrConfigError;
        out.Diagnostic = authErr.empty() ? std::string("Missing Tracker domain or API token.") : authErr;
        return out;
    }

    const std::string base = NormalizeBaseUrl(cfg.Domain);
    const std::string url = base + "/rest/api/3/myself";
    const cpr::Header headers = BuildTrackerHeaders(cfg, false);
    const cpr::Response resp =
        TrackerGetLogged("JiraClient", url, headers, TrackerProbeConnectTimeoutMs(), TrackerProbeOverallTimeoutMs());

    // BACKLOG_CODE_REVIEW.md §B2 (item 15): route through the shared reachability-probe classifier
    // (also used by PlaneClient) so the HTTP-status → probe-kind matrix lives in one place instead
    // of a per-backend hand-rolled ladder. Behaviour-preserving for every common status — pinned by
    // tests/Core/JiraClientHttp.test.cpp.
    return ClassifyReachabilityProbe(resp);
}

namespace {

constexpr std::int64_t kJiraListProjectsTtlSeconds = 300; // 5 minutes
constexpr const char* kJiraProjectListUnreadable = "The Jira project list could not be read";
// SMATCHET_DEVIATION(rule=duplication; reason=the Jira and Plane adapters share the ListProjects TTL-cache skeleton by necessity (parallel provider adapters, different mutex types); the clone re-entered the delta scan when the file-local NowUnixSeconds copies were folded into TimeNowPure.h; owner=tracker-adapters; revisit=2027-03-01)
constexpr size_t kJiraListProjectsCap = 200;

} // namespace

JiraClient::JiraClient(const TrackerConfig& cfg)
    : siteHost_(smatchet::jira_backends::NormalizeJiraHost(smatchet::cache_keys::LiveJiraDomain(cfg))) {}

const TrackerConfig& JiraClient::SiteConfig(const TrackerConfig& cfg, TrackerConfig& storage,
                                            TrackerError& outError) const {
    namespace sites = smatchet::jira_backends;
    outError = TrackerError::Ok();
    const std::string liveHost = sites::NormalizeJiraHost(cfg.Domain);
    // An unconfigured tracker (no live domain) is reported by the caller's own auth check.
    if (siteHost_.empty() || liveHost.empty() || liveHost == siteHost_) {
        return cfg;
    }
    storage = cfg;
    if (sites::SelectActive(storage, siteHost_)) {
        return storage;
    }
    LOG_WARN("JiraClient: request for site '%s' not sent: that site is no longer configured.", siteHost_.c_str());
    outError = TrackerErrorTransport("The Jira site " + siteHost_ + " is no longer configured; nothing was sent.");
    outError.RequestNotSent = true;
    return cfg;
}

const TrackerConfig& JiraClient::AuthedSiteConfig(const TrackerConfig& cfg, TrackerConfig& storage,
                                                  TrackerError& outError) const {
    const TrackerConfig& chosen = SiteConfig(cfg, storage, outError);
    std::string missing;
    if (outError.IsOk() && !EnsureTrackerAuthConfig(chosen, missing)) {
        outError = TrackerErrorAuth(missing);
    }
    return chosen;
}

void JiraClient::InvalidateListProjectsCache() {
    std::lock_guard<std::mutex> lock(listProjectsMutex_);
    cachedProjects_.clear();
    cachedProjectsAtUnix_ = 0;
    cachedProjectsSite_.clear();
}

ProjectListResult JiraClient::ListProjectsTyped() {
    // The callers save the answer under this client's site, so the list is read from that site whatever site is
    // active. A client bound to no site follows the configuration: its cached list answers only for the site and
    // account it was fetched for.
    const TrackerConfig loaded = ConfigManager::Load();
    TrackerConfig siteCfg;
    TrackerError siteError;
    const TrackerConfig& cfg = SiteConfig(loaded, siteCfg, siteError);
    if (!siteError.IsOk()) {
        return ProjectListResult::Err(siteError);
    }
    const std::string siteKey = NormalizeBaseUrl(cfg.Domain) + '\n' + ToLowerAsciiCopy(cfg.Email);

    // Fast path: serve from cache when still warm.
    {
        std::lock_guard<std::mutex> lock(listProjectsMutex_);
        const std::int64_t now = TimeNowPure::NowUnixSeconds();
        if (!cachedProjects_.empty() && cachedProjectsSite_ == siteKey &&
            (now - cachedProjectsAtUnix_) < kJiraListProjectsTtlSeconds) {
            return ProjectListResult::Ok(cachedProjects_);
        }
    }

    std::string authErr;
    if (!EnsureTrackerAuthConfig(cfg, authErr)) {
        LOG_WARN("JiraClient::ListProjects: auth/config missing: %s", authErr.c_str());
        return ProjectListResult::Err(TrackerErrorInvalidRequest(authErr));
    }

    const std::string base = NormalizeBaseUrl(cfg.Domain);
    const std::string url = base + "/rest/api/3/project";
    const cpr::Header headers = BuildTrackerHeaders(cfg);

    const cpr::Response resp = TrackerGetLogged("JiraClient", url, headers);
    if (resp.status_code != 200) {
        LOG_WARN("JiraClient::ListProjects: HTTP %ld on %s", resp.status_code, url.c_str());
        return ProjectListResult::Err(
            ClassifyRejectedTrackerResponse(resp, DescribeRejectedResponse("Listing Jira projects", resp)));
    }

    std::vector<RemoteProject> projects;
    try {
        // Bounded parse — the try can't catch a depth-bomb's destructor-time SIGSEGV
        // (audit: unbounded-recursion-DoS). Discarded on failure → !is_array() path below.
        const nlohmann::json j = smatchet::json_safe::ParseBoundedOrDiscarded(resp.text);
        if (!j.is_array()) {
            LOG_WARN("JiraClient::ListProjects: unexpected response shape (not an array).");
            return ProjectListResult::Err(TrackerErrorParse("The Jira project list was not a JSON array."));
        }
        projects.reserve(j.size() < kJiraListProjectsCap ? j.size() : kJiraListProjectsCap);
        for (const auto& p : j) {
            if (!p.is_object()) {
                continue;
            }
            RemoteProject rp;
            if (p.contains("id") && p["id"].is_string()) {
                rp.id = p["id"].get<std::string>();
            }
            if (p.contains("key") && p["key"].is_string()) {
                rp.key = p["key"].get<std::string>();
            }
            if (p.contains("name") && p["name"].is_string()) {
                rp.displayName = p["name"].get<std::string>();
            }
            // Skip entries that have neither key nor id — nothing actionable.
            if (rp.id.empty() && rp.key.empty()) {
                continue;
            }
            projects.push_back(std::move(rp));
            if (projects.size() >= kJiraListProjectsCap) {
                LOG_INFO("JiraClient::ListProjects: capping at 200 entries");
                break;
            }
        }
    } catch (const std::exception& ex) {
        LOG_WARN("JiraClient::ListProjects: parse error: %s", ex.what());
        return ProjectListResult::Err(TrackerErrorParse(std::string(kJiraProjectListUnreadable) + ": " + ex.what()));
    } catch (...) { // catch-all-ok: reported as a Parse failure, not swallowed
        LOG_WARN("JiraClient::ListProjects: parse error (unknown)");
        return ProjectListResult::Err(TrackerErrorParse(std::string(kJiraProjectListUnreadable) + "."));
    }

    {
        std::lock_guard<std::mutex> lock(listProjectsMutex_);
        cachedProjects_ = projects;
        cachedProjectsAtUnix_ = TimeNowPure::NowUnixSeconds();
        cachedProjectsSite_ = siteKey;
    }
    return ProjectListResult::Ok(std::move(projects));
}

std::string JiraClient::BuildBrowseUrl(const TrackerConfig& cfg, const std::string& issueKey) const {
    namespace sites = smatchet::jira_backends;
    if (cfg.Domain.empty() || issueKey.empty()) {
        return std::string();
    }
    if (siteHost_.empty() || sites::NormalizeJiraHost(cfg.Domain) == siteHost_) {
        return NormalizeBaseUrl(cfg.Domain) + "/browse/" + issueKey;
    }
    // Drawing code calls this, so it looks the site up instead of copying the configuration (SiteConfig). No link is
    // better than one to the same key on another site.
    const JiraBackendInstance* const site = sites::FindByHost(cfg, siteHost_);
    return site != nullptr ? NormalizeBaseUrl(site->Domain) + "/browse/" + issueKey : std::string();
}
