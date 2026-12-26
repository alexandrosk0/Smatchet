#include "LinearClient.h"

#include "ConfigManager.h"
#include "Json/BoundedJsonParse.h"
#include "LinearClientHelpers.h"
#include "LinearIssueSearch.h"
#include "LinearMutationPure.h"
#include "LinearQueryFromJql.h"
#include "Logger.h"
#include "Tracker/StreamedFetchCollect.h"
#include "TrackerFieldSchema.h"
#include "TrackerHttpClient.h"
#include "TrackerHttpPure.h"
#include "TrackerHttpUtils.h"

#include <cpr/cpr.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <map>
#include <utility>

// LinearClient — fourth tracker backend (docs/plans/linear-tracker-backend.md).
// This TU holds the read shell: GraphQL transport + connectivity + field catalog +
// read sync. The mutation surface (issueUpdate/issueCreate/commentCreate) lives in
// LinearIssueMutation.cpp (slice 3), split out like JiraIssueMutation.cpp.
// Mirrors GitHubClient's shell precisely (per-request #979 credential resolution,
// thin-adapter/pure-TU split, role self-returns). All GraphQL POSTs route through
// the shared TrackerPostLogged helper — GraphQL is POST-only.

using smatchet::linear::BuildLinearHeaders;

namespace {

const char* const kApiKeyMissingError =
    "Linear API key not configured (set Preferences > Tracker > Backend & credentials > API Key)";

// Fixed Linear priority scale (Int 0–4). Stable IDs; the field catalog reuses
// these for the read-only priority column (plan § Approach: priority is the
// fixed enum, no fetch).
struct PriorityOption {
    const char* id;
    const char* label;
};
const PriorityOption kPriorityOptions[] = {
    {"0", "No priority"}, {"1", "Urgent"}, {"2", "High"}, {"3", "Medium"}, {"4", "Low"},
};

// Lowercase an ASCII string for the rate-limit header fold (cpr keys are
// mixed-case; the cpr-free parser keys on lowercase names).
std::string ToLowerAscii(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(s[i]))));
    }
    return out;
}

// True when a parsed `{ viewer { id name } }` response carries a non-empty
// viewer.id (the authenticated-reachable signal). `outName` receives viewer.name
// when present. Safe on any shape (Pillar 3).
bool ProbeViewerIdPresent(const nlohmann::json& parsed, std::string& outName) {
    outName.clear();
    if (!parsed.is_object() || !parsed.contains("data") || !parsed["data"].is_object() ||
        !parsed["data"].contains("viewer") || !parsed["data"]["viewer"].is_object()) {
        return false;
    }
    const nlohmann::json& viewer = parsed["data"]["viewer"];
    outName = viewer.value("name", std::string());
    return !viewer.value("id", std::string()).empty();
}

// Log a single probe/catalog response's rate-limit headers at DEBUG.
void LogRateLimitHeaders(const cpr::Header& headers) {
    std::map<std::string, std::string> lowered;
    for (cpr::Header::const_iterator it = headers.begin(); it != headers.end(); ++it) {
        lowered[ToLowerAscii(it->first)] = it->second;
    }
    const smatchet::linear::LinearRateLimit rl = smatchet::linear::ParseLinearRateLimitHeaders(lowered);
    if (!rl.Present()) {
        return;
    }
    LOG_DEBUG("LinearClient: rate-limit requests=%ld/%ld reset=%lld complexity=%ld/%ld cost=%ld", rl.RequestsRemaining,
              rl.RequestsLimit, static_cast<long long>(rl.RequestsResetUnixSec), rl.ComplexityRemaining,
              rl.ComplexityLimit, rl.Complexity);
}

// Resolve the active view's query text, mirroring the Plane/Jira convention:
// the active view's Jql wins; an empty/absent active view falls back to the
// settled cfg.JqlQuery (the global query box). This is the text fed to the
// JQL-subset → IssueFilter translator.
std::string ActiveViewQueryFromStore(const ViewsStore* views, const TrackerConfig& cfg) {
    if (views != nullptr) {
        for (const ViewDefinition& view : views->Views) {
            if (view.Id == views->ActiveViewId) {
                if (!view.Jql.empty()) {
                    return view.Jql;
                }
                break;
            }
        }
    }
    return cfg.JqlQuery;
}

} // namespace

ITrackerIssueReader& LinearClient::Reader() { return *this; }
ITrackerConnectivity& LinearClient::Connectivity() { return *this; }
ITrackerFieldCatalog* LinearClient::FieldCatalog() { return this; }
ITrackerIssueMutations* LinearClient::Mutations() { return this; }
// Collaboration (comment posting) self-returns as of slice 3 (AddIssueCommentPlain
// in LinearIssueMutation.cpp). Activity (feed) stays nullptr — the activity-feed
// role is out of MVP scope (facade contract is "nullptr if unsupported",
// ITrackerBackend.h).
ITrackerCollaboration* LinearClient::Collaboration() { return this; }
ITrackerActivity* LinearClient::Activity() { return nullptr; }

LinearClient::LinearClient(const std::string& baseUrl, const std::string& apiKey)
    : baseUrl_(baseUrl.empty() ? std::string(smatchet::linear::kDefaultLinearApiUrl) : baseUrl), apiKey_(apiKey),
      lastLoggedKeyBytes_(apiKey.size()) {
    LOG_INFO("LinearClient: ctor baseUrl='%s' key_bytes=%zu", baseUrl_.c_str(), apiKey_.size());
}

smatchet::linear::LinearRequestAuth LinearClient::ResolveAuth(const TrackerConfig* configOverride) const {
    // Issue #979 — per-request credential resolution (see header). cfg-less call
    // paths read the settled on-disk config; by mutation/probe time the debounced
    // prefs save has flushed. The live key is authoritative (empty live key =
    // user cleared it), the API URL falls back to the ctor snapshot.
    TrackerConfig loaded;
    const TrackerConfig* cfg = configOverride;
    if (!cfg) {
        loaded = ConfigManager::Load();
        cfg = &loaded;
    }
    const smatchet::linear::LinearRequestAuth auth =
        smatchet::linear::ResolveLinearRequestAuth(cfg->LinearBaseUrl, cfg->LinearApiKey, baseUrl_);
    // Rotation visibility — pairs with the ctor `key_bytes=` line. atomic
    // exchange: this const method runs concurrently on the sync worker, the
    // connectivity-probe async, and the UI thread (mirrors GitHubClient).
    const std::size_t prev = lastLoggedKeyBytes_.exchange(auth.ApiKey.size(), std::memory_order_relaxed);
    if (auth.ApiKey.size() != prev) {
        LOG_INFO("LinearClient: per-request credential resolution key_bytes=%zu (ctor snapshot=%zu, source=%s)",
                 auth.ApiKey.size(), apiKey_.size(), configOverride ? "live-cfg" : "disk");
    }
    return auth;
}

std::string LinearClient::GetTrackerType() const { return "Linear"; }

TrackerReachabilityProbeResult LinearClient::ProbeReachability(const TrackerConfig& cfg) {
    // `query { viewer { id name } }` — the cheapest authenticated Linear call.
    // viewer.id present → AuthenticatedReachable; auth/4xx or GraphQL errors →
    // ReachableAuthOrConfigError; a transport-shaped error → TransportDown (the
    // same shape Jira/GitHub probes use so the connectivity banner is uniform).
    // Issue #979 — resolve from the caller's live cfg so a key entered after this
    // client was constructed makes the very next probe succeed.
    const smatchet::linear::LinearRequestAuth auth = ResolveAuth(&cfg);
    TrackerReachabilityProbeResult out;
    if (auth.ApiKey.empty()) {
        out.Kind = TrackerReachabilityProbeKind::ReachableAuthOrConfigError;
        out.Diagnostic = kApiKeyMissingError;
        return out;
    }

    const std::string body =
        smatchet::linear::BuildGraphQLBody("query { viewer { id name } }", nlohmann::json::object());
    const cpr::Response resp = TrackerPostLogged("LinearClient", auth.ApiUrl, BuildLinearHeaders(auth.ApiKey), body);
    LogRateLimitHeaders(resp.header);

    const long sc = resp.status_code;
    // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
    nlohmann::json parsed = smatchet::json_safe::ParseBoundedOrDiscarded(resp.text);
    std::string errorMessage;
    const bool hasErrors = !parsed.is_discarded() && smatchet::linear::LinearResponseHasErrors(parsed, errorMessage);

    std::string viewerName;
    if (sc == 200 && !hasErrors && ProbeViewerIdPresent(parsed, viewerName)) {
        out.Kind = TrackerReachabilityProbeKind::AuthenticatedReachable;
        out.Diagnostic = viewerName.empty() ? std::string("HTTP 200") : (std::string("HTTP 200 (") + viewerName + ")");
        return out;
    }

    // A transport-shaped failure (HTTP 0 / timeout / DNS) → offline banner. N12 item 13b: the
    // cpr-level signal (status <= 0, or a curl error message) is the transport authority — the
    // old text sniff could misread a GraphQL error BODY mentioning "timeout" (HTTP 200) as an
    // outage and flip the offline banner on a reachable server.
    const std::string transportMsg = resp.error.message.empty() ? errorMessage : resp.error.message;
    if (sc <= 0 || !resp.error.message.empty()) {
        out.Kind = TrackerReachabilityProbeKind::TransportDown;
        out.Diagnostic = transportMsg.empty() ? std::string("Unknown network error") : transportMsg;
        return out;
    }

    if (sc >= 500 && sc < 600) {
        out.Kind = TrackerReachabilityProbeKind::ServiceUnavailable;
        out.Diagnostic = std::string("HTTP ") + std::to_string(sc);
        return out;
    }

    // Everything else — auth (401/403), 200-with-errors, or a 4xx config error —
    // is "reached us but auth/config is off". Same banner shape across backends.
    out.Kind = TrackerReachabilityProbeKind::ReachableAuthOrConfigError;
    const std::string detail =
        hasErrors ? errorMessage : smatchet::linear::ExtractLinearErrorMessage(static_cast<int>(sc), resp.text);
    out.Diagnostic = std::string("HTTP ") + std::to_string(sc) + (detail.empty() ? "" : (" (" + detail + ")"));
    return out;
}

std::string LinearClient::ExtractProjectFromQuery(const std::string& query) const {
    // Linear's draft scope anchor is the team key — best-effort extract from a
    // `team = X` clause in the JQL-shaped query. The translator owns the full
    // filter; here we only need the bare team key for project-resolution plumbing.
    const auto translated = smatchet::linear::TranslateJqlToLinearFilter(query);
    if (translated.HasFilter()) {
        nlohmann::json::const_iterator teamIt = translated.Filter.find("team");
        if (teamIt != translated.Filter.end() && teamIt->is_object()) {
            nlohmann::json::const_iterator keyIt = teamIt->find("key");
            if (keyIt != teamIt->end() && keyIt->is_object()) {
                nlohmann::json::const_iterator eqIt = keyIt->find("eq");
                if (eqIt != keyIt->end() && eqIt->is_string()) {
                    return eqIt->get<std::string>();
                }
            }
        }
    }
    return "";
}

ProjectListResult LinearClient::ListProjectsTyped() {
    // Linear "projects" in Smatchet's draft-scope sense ARE Linear teams (plan §
    // Approach). cfg-less interface — resolve from the settled on-disk config.
    const smatchet::linear::LinearRequestAuth auth = ResolveAuth(nullptr);
    if (auth.ApiKey.empty()) {
        LOG_WARN("LinearClient::ListProjects: no API key configured");
        return ProjectListResult::Err(TrackerErrorAuth(kApiKeyMissingError));
    }
    const std::string body = smatchet::linear::BuildGraphQLBody("query { teams(first: 100) { nodes { id key name } } }",
                                                                nlohmann::json::object());
    const cpr::Response resp = TrackerPostLogged("LinearClient", auth.ApiUrl, BuildLinearHeaders(auth.ApiKey), body);
    LogRateLimitHeaders(resp.header);

    // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
    nlohmann::json parsed = smatchet::json_safe::ParseBoundedOrDiscarded(resp.text);
    std::string errorMessage;
    if (resp.status_code != 200 || smatchet::linear::LinearResponseHasErrors(parsed, errorMessage)) {
        const std::string msg =
            errorMessage.empty()
                ? smatchet::linear::ExtractLinearErrorMessage(static_cast<int>(resp.status_code), resp.text)
                : errorMessage;
        LOG_ERROR("LinearClient::ListProjects: HTTP %ld — %s", resp.status_code, msg.c_str());
        std::string detail = DescribeRejectedResponse("Listing Linear teams", resp);
        if (!msg.empty()) {
            detail += " — " + msg;
        }
        // A rejected response is classified like every other client's (unreachable host → Transport, 403
        // with Retry-After → RateLimited, RequestNotSent kept). A 200 carrying GraphQL errors is a refusal,
        // not a success: ClassifyRejectedHttpStatus keeps it non-Ok.
        return ProjectListResult::Err(resp.status_code != 200 ? ClassifyRejectedTrackerResponse(resp, detail)
                                                              : ClassifyRejectedHttpStatus(resp.status_code, detail));
    }
    if (parsed.is_discarded() || !parsed.is_object() || !parsed.contains("data") || !parsed["data"].is_object() ||
        !parsed["data"].contains("teams") || !parsed["data"]["teams"].is_object()) {
        LOG_ERROR("LinearClient::ListProjects: response missing data.teams");
        return ProjectListResult::Err(TrackerErrorParse("The Linear team list response had no data.teams."));
    }
    std::vector<RemoteProject> out;
    const nlohmann::json& nodes = parsed["data"]["teams"].value("nodes", nlohmann::json::array());
    if (!nodes.is_array()) {
        return ProjectListResult::Err(TrackerErrorParse("The Linear team list was not an array."));
    }
    for (nlohmann::json::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if (!it->is_object()) {
            continue;
        }
        RemoteProject p;
        p.id = it->value("id", std::string());
        p.key = it->value("key", std::string());
        p.displayName = it->value("name", std::string());
        out.push_back(p);
    }
    LOG_INFO("LinearClient::ListProjects: %zu teams", out.size());
    return ProjectListResult::Ok(std::move(out));
}

std::vector<CachedTicket> LinearClient::FetchIssues(bool* outFullSyncCompleted, const TrackerConfig* configOverride,
                                                    const ViewsStore* viewsOverride, std::string* outFetchError,
                                                    std::string* outWarning, TrackerError* outFetchErrorStructured) {
    // Thin shim — resolve config + active-view query, then delegate to the
    // standalone GraphQL fetcher (mirrors GitHubClient::FetchIssues). Called on a
    // worker thread by TicketSyncService (never the UI thread, Pillar 2).
    const TrackerConfig cfg = configOverride ? *configOverride : ConfigManager::Load();
    const smatchet::linear::LinearRequestAuth auth = ResolveAuth(&cfg); // issue #979 — live-cfg credentials
    if (auth.ApiKey.empty()) {
        if (outFetchError) {
            *outFetchError = kApiKeyMissingError;
        }
        if (outFetchErrorStructured) {
            // Same classification the key-less FetchIssuesForKeys path already uses.
            *outFetchErrorStructured = TrackerErrorAuth(kApiKeyMissingError);
        }
        return {};
    }
    const std::string viewQuery = ActiveViewQueryFromStore(viewsOverride, cfg);
    return smatchet::linear::FetchIssuesViaGraphQl(auth.ApiUrl, auth.ApiKey, cfg.LinearTeamId, cfg.LinearTeamKey,
                                                   viewQuery, outFullSyncCompleted, outFetchError, outWarning, nullptr,
                                                   outFetchErrorStructured);
}

TrackerIssueFetchSummary LinearClient::FetchIssuesStreamed(const BatchCallback& onBatch,
                                                           const CancelCallback& shouldCancel,
                                                           const TrackerConfig* configOverride,
                                                           const ViewsStore* viewsOverride) {
    // Per-page emission (mirrors GitHubClient::FetchIssuesStreamed) — each mapped
    // page is posted to onBatch immediately so the grid populates progressively.
    TrackerIssueFetchSummary summary;
    const TrackerConfig cfg = configOverride ? *configOverride : ConfigManager::Load();
    const smatchet::linear::LinearRequestAuth auth = ResolveAuth(&cfg); // issue #979 — live-cfg credentials
    if (auth.ApiKey.empty()) {
        summary.FetchError = kApiKeyMissingError;
        summary.Error = TrackerErrorAuth(kApiKeyMissingError);
        return summary;
    }

    const std::string viewQuery = ActiveViewQueryFromStore(viewsOverride, cfg);
    smatchet::tracker::StreamedPageEmitter emitter("LinearClient", onBatch, shouldCancel);
    smatchet::linear::FetchIssuesViaGraphQl(
        auth.ApiUrl, auth.ApiKey, cfg.LinearTeamId, cfg.LinearTeamKey, viewQuery, &summary.FullSyncCompleted,
        &summary.FetchError, &summary.Warning,
        [&emitter](const std::vector<CachedTicket>& page, bool isLast) { emitter.Emit(page, isLast); }, &summary.Error);
    emitter.Finish(summary);
    return summary;
}

Result<std::vector<CachedTicket>, TrackerError>
LinearClient::FetchIssuesForKeys(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                                 const ViewsStore& /*views*/) {
    // Single batched `or:[{team,number}]` query per call (issue #979 — live-cfg
    // credentials). The team scope is embedded per-key in the filter, so the
    // configured team isn't consulted here.
    using KeysResult = Result<std::vector<CachedTicket>, TrackerError>;
    const smatchet::linear::LinearRequestAuth auth = ResolveAuth(&cfg);
    if (auth.ApiKey.empty()) {
        return KeysResult::Err(TrackerErrorAuth(kApiKeyMissingError));
    }
    return smatchet::linear::FetchIssuesForKeysViaGraphQl(auth.ApiUrl, auth.ApiKey, issueKeys);
}

std::string LinearClient::ResolveDisplayValue(const std::string& /*fieldId*/, const TrackerField* field,
                                              const std::string& value) const {
    // Mirror GitHub: select-like values are already display-ready strings on the
    // mapped ticket. When the grid hands us an option Id (UUID), resolve it to
    // the option's display text via the field's AllowedValueOptions.
    if (field != nullptr) {
        for (std::size_t i = 0; i < field->AllowedValueOptions.size(); ++i) {
            if (field->AllowedValueOptions[i].Id == value) {
                return field->AllowedValueOptions[i].Value;
            }
        }
    }
    return value;
}

std::string LinearClient::BuildBrowseUrl(const TrackerConfig& /*cfg*/, const std::string& /*issueKey*/) const {
    // Slice 1: the persisted `url` field (LinearIssueMappingPure writes the issue
    // `url` into CachedTicket::fieldValues["url"]) drives the browse action, so
    // there is no key→URL reconstruction here. Returning empty avoids guessing a
    // broken workspace URL (plan § Approach). Slice 2+ may compose from the
    // workspace URL if a key arrives without a cached url.
    return "";
}

std::string LinearClient::BuildIssueKeyQuery(const std::string& issueKey) const {
    smatchet::linear::ParsedLinearIssueKey parsed;
    return smatchet::linear::ParseLinearIssueKey(issueKey, parsed) ? "key = \"" + issueKey + "\"" : std::string();
}

namespace {

void AddCatalogTextField(TrackerFieldCatalogResult& catalog, const char* id, const char* name) {
    TrackerField f;
    f.Id = id;
    f.Name = name;
    f.Type = "string";
    f.Family = TrackerFieldFamily::Text; // without a family an offline edit cannot be queued
    catalog.Fields.push_back(std::move(f));
}

// One of the team's option lists, and the catalog field it fills.
struct TeamOptionList {
    const char* Connection; // the GraphQL field of `team`
    const char* NodeFields;
    const char* DisplayKey; // which of them is shown; `name` when it is empty
    const char* FieldId;
    const char* FieldName;
    TrackerFieldFamily Family;
    // The most requests spent on the list. Labels get one: their cell is a multi-select, which copies its options for
    // every visible row on every frame.
    int MaxPages;
};

constexpr int kOptionsPerPage = 250; // the most Linear allows
const TeamOptionList kTeamOptionLists[] = {
    {"states", "id name type", "name", "status", "Status", TrackerFieldFamily::Status, 4},
    {"members", "id name displayName", "displayName", "assignee", "Assignee", TrackerFieldFamily::UserSingle, 4},
    {"labels", "id name", "name", "labels", "Labels", TrackerFieldFamily::Labels, 1},
    {"projects", "id name", "name", "project", "Project", TrackerFieldFamily::SelectSingle, 4},
};

// `connection(first:…){nodes{…} pageInfo{…}}` for one option list.
std::string TeamOptionSelection(const TeamOptionList& list, const char* afterArgument) {
    return std::string(list.Connection) + "(first:" + std::to_string(kOptionsPerPage) + afterArgument + "){nodes{" +
           list.NodeFields + "} pageInfo{hasNextPage endCursor}}";
}

// Appends the options of one page of `list`; returns the cursor of the next page, empty at the end.
std::string AppendTeamOptions(const nlohmann::json& team, const TeamOptionList& list, TrackerField& field) {
    const auto connection = team.find(list.Connection);
    if (connection == team.end() || !connection->is_object()) {
        return std::string();
    }
    const auto nodes = connection->find("nodes");
    if (nodes != connection->end() && nodes->is_array()) {
        std::size_t read = 0;
        for (const nlohmann::json& node : *nodes) {
            if (++read > static_cast<std::size_t>(kOptionsPerPage)) {
                break; // more than was asked for; the grid copies this list often
            }
            TrackerFieldOption option;
            option.Id = smatchet::linear::StringOrEmpty(node, "id");
            option.Value = smatchet::linear::StringOrEmpty(node, list.DisplayKey);
            if (option.Value.empty()) {
                option.Value = smatchet::linear::StringOrEmpty(node, "name");
            }
            if (option.Id.empty()) {
                continue;
            }
            if (!option.Value.empty()) {
                field.AllowedValues.push_back(option.Value);
            }
            field.AllowedValueOptions.push_back(std::move(option));
        }
    }
    return smatchet::linear::NextLinearCursor(*connection);
}

// The `team` object of a catalog answer.
Result<nlohmann::json, TrackerError> FetchTeamOptions(const smatchet::linear::LinearRequestAuth& auth,
                                                      const std::string& query, const nlohmann::json& variables) {
    using TeamResult = Result<nlohmann::json, TrackerError>;
    Result<nlohmann::json, TrackerError> answer =
        smatchet::linear::PostLinearGraphQl(auth.ApiUrl, auth.ApiKey, query, variables);
    if (!answer) {
        LOG_ERROR("LinearClient::FetchFieldCatalog: %s", answer.error().Detail.c_str());
        return answer;
    }
    const nlohmann::json::json_pointer teamPath("/data/team");
    if (!answer.value().contains(teamPath) || !answer.value().at(teamPath).is_object()) {
        return TeamResult::Err(TrackerErrorParse("Linear field-catalog response missing data.team"));
    }
    return TeamResult::Ok(std::move(answer.value().at(teamPath)));
}

// Reads the pages of `list` after the first one. A failed page fails the catalog: a cut list would replace the saved
// full one (Pillar 6).
TrackerError FetchRemainingTeamOptions(const smatchet::linear::LinearRequestAuth& auth, const std::string& teamId,
                                       const TeamOptionList& list, std::string cursor, TrackerField& field) {
    for (int page = 1; !cursor.empty(); ++page) {
        if (page >= list.MaxPages) {
            LOG_WARN("LinearClient: team %s has more %s than the %zu offered", teamId.c_str(), list.Connection,
                     field.AllowedValueOptions.size());
            break;
        }
        nlohmann::json variables = nlohmann::json::object();
        variables["id"] = teamId;
        variables["after"] = cursor;
        const Result<nlohmann::json, TrackerError> team = FetchTeamOptions(
            auth,
            "query($id:String!,$after:String){ team(id:$id){ " + TeamOptionSelection(list, ", after:$after") + " } }",
            variables);
        if (!team) {
            return team.error();
        }
        cursor = AppendTeamOptions(team.value(), list, field);
    }
    return TrackerError::Ok();
}

// Append the fixed 0–4 priority field (no fetch — plan § Approach).
void AddCatalogPriorityField(TrackerFieldCatalogResult& catalog) {
    TrackerField f;
    f.Id = "priority";
    f.Name = "Priority";
    f.Type = "string";
    f.Family = TrackerFieldFamily::SelectSingle;
    for (std::size_t i = 0; i < sizeof(kPriorityOptions) / sizeof(kPriorityOptions[0]); ++i) {
        TrackerFieldOption opt;
        opt.Id = kPriorityOptions[i].id;
        opt.Value = kPriorityOptions[i].label;
        f.AllowedValueOptions.push_back(opt);
        f.AllowedValues.push_back(opt.Value);
    }
    catalog.Fields.push_back(std::move(f));
}

} // namespace

namespace smatchet {
namespace linear {

Result<nlohmann::json, TrackerError> PostLinearGraphQl(const std::string& apiUrl, const std::string& apiKey,
                                                       const std::string& document, const nlohmann::json& variables,
                                                       nlohmann::json* outRefused) {
    using GraphQlResult = Result<nlohmann::json, TrackerError>;
    /* PILLAR2_WORKER_ONLY */ // est-latency: 15000ms
    const cpr::Response resp =
        TrackerPostLogged("LinearClient", apiUrl, BuildLinearHeaders(apiKey), BuildGraphQLBody(document, variables));
    LogRateLimitHeaders(resp.header);
    // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
    nlohmann::json parsed = smatchet::json_safe::ParseBoundedOrDiscarded(resp.text);
    std::string message;
    const bool refused = !parsed.is_discarded() && LinearResponseHasErrors(parsed, message);
    if (message.empty()) {
        message = ExtractLinearErrorMessage(static_cast<int>(resp.status_code), resp.text);
    }
    if (refused && outRefused != nullptr) {
        *outRefused = parsed;
    }
    message = RedactHttpBodyForLog(message); // Linear's own text: no reflected key, bounded length
    const TrackerErrorKind kind = LinearResponseErrorKind(parsed);
    if (kind == TrackerErrorKind::RateLimited || kind == TrackerErrorKind::ServerError) {
        return GraphQlResult::Err(MakeTrackerError(kind, std::move(message), static_cast<int>(resp.status_code)));
    }
    if (resp.status_code != 200) {
        return GraphQlResult::Err(ClassifyRejectedTrackerResponse(resp, message));
    }
    if (parsed.is_discarded()) {
        return GraphQlResult::Err(TrackerErrorParse(std::move(message)));
    }
    if (refused) {
        return GraphQlResult::Err(TrackerErrorInvalidRequest(std::move(message)));
    }
    return GraphQlResult::Ok(std::move(parsed));
}

Result<std::string, TrackerError> ResolveLinearTeamIdByKey(const std::string& apiUrl, const std::string& apiKey,
                                                           const std::string& teamKey) {
    using TeamResult = Result<std::string, TrackerError>;
    const Result<nlohmann::json, TrackerError> answer = PostLinearGraphQl(
        apiUrl, apiKey, "query { teams(first: 100) { nodes { id key name } } }", nlohmann::json::object());
    if (!answer) {
        TrackerError error = answer.error();
        error.Detail = "Linear team lookup failed: " + error.Detail;
        return TeamResult::Err(std::move(error));
    }
    const nlohmann::json& parsed = answer.value();
    const nlohmann::json::json_pointer nodesPath("/data/teams/nodes");
    if (!parsed.contains(nodesPath) || !parsed.at(nodesPath).is_array()) {
        return TeamResult::Err(TrackerErrorParse("Linear team lookup returned an unreadable answer."));
    }
    const nlohmann::json& nodes = parsed.at(nodesPath);
    const auto team = std::find_if(nodes.begin(), nodes.end(), [&teamKey](const nlohmann::json& node) {
        return smatchet::linear::StringOrEmpty(node, "key") == teamKey;
    });
    const std::string teamId = team == nodes.end() ? std::string() : smatchet::linear::StringOrEmpty(*team, "id");
    if (teamId.empty()) {
        return TeamResult::Err(TrackerErrorInvalidRequest("Linear team '" + teamKey + "' was not found."));
    }
    return TeamResult::Ok(teamId);
}

} // namespace linear
} // namespace smatchet

Result<TrackerFieldCatalogResult, TrackerError> LinearClient::FetchFieldCatalog(const TrackerConfig& cfg,
                                                                                const std::string& projectKey) {
    using CatalogResult = Result<TrackerFieldCatalogResult, TrackerError>;
    // Per-team catalog: title, description, status (states), assignee (members), labels, project, +
    // the fixed priority enum. Option UUIDs in TrackerFieldOption::Id, display in
    // ::Value (plan § Approach). cfg-carrying — resolve from the live cfg (#979).
    const smatchet::linear::LinearRequestAuth auth = ResolveAuth(&cfg);
    if (auth.ApiKey.empty()) {
        return CatalogResult::Err(TrackerErrorAuth(kApiKeyMissingError));
    }
    std::string teamId = cfg.LinearTeamId;
    if (teamId.empty()) {
        const std::string& teamKey = !projectKey.empty() ? projectKey : cfg.LinearTeamKey;
        if (teamKey.empty()) {
            return CatalogResult::Err(TrackerErrorInvalidRequest(
                "LinearClient::FetchFieldCatalog: no Linear team configured (set Preferences > Tracker > Backend & "
                "credentials > Team Key, or Team)"));
        }
        Result<std::string, TrackerError> resolved =
            smatchet::linear::ResolveLinearTeamIdByKey(auth.ApiUrl, auth.ApiKey, teamKey);
        if (!resolved) {
            return CatalogResult::Err(resolved.error());
        }
        teamId = std::move(resolved.value());
    }

    std::string query = "query($id:String!){ team(id:$id){ id";
    for (const TeamOptionList& list : kTeamOptionLists) {
        query += " " + TeamOptionSelection(list, "");
    }
    query += " } }";
    nlohmann::json variables = nlohmann::json::object();
    variables["id"] = teamId;
    const Result<nlohmann::json, TrackerError> team = FetchTeamOptions(auth, query, variables);
    if (!team) {
        return CatalogResult::Err(team.error());
    }

    TrackerFieldCatalogResult outCatalog;
    AddCatalogTextField(outCatalog, "summary", "Title");
    AddCatalogTextField(outCatalog, "description", "Description");
    for (const TeamOptionList& list : kTeamOptionLists) {
        TrackerField field;
        field.Id = list.FieldId;
        field.Name = list.FieldName;
        field.Type = "string";
        field.Family = list.Family;
        const TrackerError rest =
            FetchRemainingTeamOptions(auth, teamId, list, AppendTeamOptions(team.value(), list, field), field);
        if (!rest.IsOk()) {
            return CatalogResult::Err(rest);
        }
        outCatalog.Fields.push_back(std::move(field));
    }
    AddCatalogPriorityField(outCatalog);
    LOG_INFO("LinearClient::FetchFieldCatalog: team=%s fields=%zu", teamId.c_str(), outCatalog.Fields.size());
    return CatalogResult::Ok(std::move(outCatalog));
}

Result<std::unordered_map<std::string, bool>, TrackerError>
LinearClient::FetchIssueEditMeta(const TrackerConfig& /*cfg*/, const std::string& /*issueKeyOrId*/) {
    using EditMetaResult = Result<std::unordered_map<std::string, bool>, TrackerError>;
    // Linear has no per-issue permission API: every catalog field is editable with a write-scoped key, and the
    // field ids are fixed, so no request is made.
    std::unordered_map<std::string, bool> outFieldIdCanEdit;
    for (const char* id : {"summary", "description", "status", "assignee", "labels", "priority", "project"}) {
        outFieldIdCanEdit[id] = true;
    }
    return EditMetaResult::Ok(std::move(outFieldIdCanEdit));
}

// UpdateIssueFields / BuildFieldPayload / BuildCreatePayload / CreateIssue
// (ITrackerIssueMutations; UpdateField is the interface default) + AddIssueCommentPlain
// (ITrackerCollaboration) live in LinearIssueMutation.cpp — the GraphQL mutation surface is split out of
// this read shell exactly like JiraIssueMutation.cpp / PlaneIssueMutation.cpp.
