#include "LinearClient.h"

#include "CacheBackendKeyPure.h"
#include "LinearAccount.h"
#include "ConfigManager.h"
#include "Json/BoundedJsonParse.h"
#include "LinearClientHelpers.h"
#include "LinearGraphQl.h"
#include "LinearIssueSearch.h"
#include "LinearMutationPure.h"
#include "LinearQueryFromJql.h"
#include "Logger.h"
#include "StringUtil.h"
#include "Sync/JqlChangedSincePure.h"
#include "TimeNowPure.h"
#include "Tracker/NamedIssueView.h"
#include "Tracker/StreamedFetchCollect.h"
#include "TrackerFieldSchema.h"
#include "TrackerHttpClient.h"
#include "TrackerHttpPure.h"
#include "TrackerHttpUtils.h"
#include "UuidPure.h"

#include <cpr/cpr.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <utility>

// LinearClient — fourth tracker backend (docs/plans/linear-tracker-backend.md).
// This TU holds the read shell: GraphQL transport + connectivity + field catalog +
// read sync. The mutation surface (issueUpdate/issueCreate/commentCreate) lives in
// LinearIssueMutation.cpp (slice 3), split out like JiraIssueMutation.cpp.
// Mirrors GitHubClient's shell precisely (per-request #979 credential resolution,
// thin-adapter/pure-TU split, role self-returns). All GraphQL POSTs route through
// PostLinearQuery (LinearGraphQl.h), except the probe, which must not wait for retries.

namespace named_view = smatchet::named_view;
using smatchet::linear::BuildLinearHeaders;
using smatchet::linear::kApiKeyMissingError;

namespace {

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

// One answer to the reachability query.
struct ViewerAnswer {
    cpr::Response Response;
    bool HasErrors = false;
    TrackerErrorKind NamedError = TrackerErrorKind::None; // a spent allowance or a refused key, when the errors say so
    std::string ErrorMessage;
    TrackerAccountIdentity Account;

    // The key works. Whether the workspace is known too does not matter for that.
    bool Authenticated() const { return Response.status_code == 200 && !Account.UserId.empty(); }
};

// What the reachability answer says about the key's account. Safe on any shape (Pillar 3).
TrackerAccountIdentity ReadViewerAccount(const nlohmann::json& parsed) {
    TrackerAccountIdentity account;
    if (!parsed.is_object()) {
        return account;
    }
    const nlohmann::json::const_iterator data = parsed.find("data");
    if (data == parsed.end() || !data->is_object()) {
        return account;
    }
    const nlohmann::json::const_iterator viewer = data->find("viewer");
    if (viewer != data->end() && viewer->is_object()) {
        account.UserId = smatchet::linear::StringOrEmpty(*viewer, "id");
    }
    const nlohmann::json::const_iterator organization = data->find("organization");
    if (organization != data->end() && organization->is_object()) {
        account.WorkspaceId = smatchet::linear::StringOrEmpty(*organization, "id");
        account.WorkspaceName = smatchet::linear::StringOrEmpty(*organization, "name");
        account.WorkspaceUrlName = smatchet::linear::StringOrEmpty(*organization, "urlKey");
    }
    return account;
}

ViewerAnswer AskViewer(const smatchet::linear::LinearRequestAuth& auth, const char* query) {
    ViewerAnswer answer;
    answer.Response = TrackerPostQueryLogged("LinearClient", auth.ApiUrl, BuildLinearHeaders(auth.ApiKey),
                                             smatchet::linear::BuildGraphQLBody(query, nlohmann::json::object()),
                                             TrackerProbeConnectTimeoutMs(), TrackerProbeOverallTimeoutMs());
    // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
    const nlohmann::json parsed = smatchet::json_safe::ParseBoundedOrDiscarded(answer.Response.text);
    answer.HasErrors = !parsed.is_discarded() && smatchet::linear::LinearResponseHasErrors(parsed, answer.ErrorMessage);
    if (answer.HasErrors) {
        answer.NamedError = smatchet::linear::LinearErrorsKind(parsed);
    }
    answer.Account = ReadViewerAccount(parsed);
    return answer;
}

bool NamesItsIssues(const std::string& query) {
    return named_view::ReadNamedView("Linear", query).Kind != named_view::NamedViewKind::NotNamed;
}

// Resolve the active view's query text, mirroring the Plane/Jira convention:
// the active view's Jql wins; an empty/absent active view falls back to the
// settled cfg.JqlQuery (the global query box). This is the text fed to the
// JQL-subset → IssueFilter translator. The stored text of a view that names its issues is not one: there the query of
// the settings is the edited one, which this read is for.
std::string ActiveViewQueryFromStore(const ViewsStore* views, const TrackerConfig& cfg) {
    if (views != nullptr) {
        for (const ViewDefinition& view : views->Views) {
            if (view.Id == views->ActiveViewId) {
                if (!view.Jql.empty() && !NamesItsIssues(view.Jql)) {
                    return view.Jql;
                }
                break;
            }
        }
    }
    return cfg.JqlQuery;
}

} // namespace

// SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
ITrackerIssueReader& LinearClient::Reader() { return *this; }
ITrackerConnectivity& LinearClient::Connectivity() { return *this; }
ITrackerFieldCatalog* LinearClient::FieldCatalog() { return this; }
ITrackerIssueMutations* LinearClient::Mutations() { return this; }
ITrackerCollaboration* LinearClient::Collaboration() { return this; }
ITrackerActivity* LinearClient::Activity() { return this; }

LinearClient::LinearClient(const std::string& baseUrl, const std::string& apiKey)
    : baseUrl_(baseUrl.empty() ? std::string(smatchet::linear::kDefaultLinearApiUrl) : baseUrl), apiKey_(apiKey),
      lastLoggedKeyBytes_(apiKey.size()) {
    LOG_INFO("LinearClient: ctor baseUrl='%s' key_bytes=%zu", baseUrl_.c_str(), apiKey_.size());
}

LinearClient::LinearClient(const TrackerConfig& cfg) : LinearClient(cfg.LinearBaseUrl, cfg.LinearApiKey) {
    siteKey_ = smatchet::cache_keys::ResolvePaneCacheKey(cfg, "Linear");
    if (siteKey_ != smatchet::cache_keys::CacheBackendKeyKind(siteKey_)) {
        teamId_ = cfg.LinearTeamId;
        teamKey_ = cfg.LinearTeamKey;
    }
}

Result<smatchet::linear::LinearRequestAuth, TrackerError> LinearClient::SiteAuth(const TrackerConfig& cfg) const {
    using AuthResult = Result<smatchet::linear::LinearRequestAuth, TrackerError>;
    // The bare key names no site: only the API key the client was made with is known to be of it.
    const bool otherKey = siteKey_ == "Linear" && smatchet::linear_account::KeyHashOf(cfg.LinearApiKey) !=
                                                      smatchet::linear_account::KeyHashOf(apiKey_);
    if (otherKey || !smatchet::cache_keys::ConfigNamesCacheKeySite(cfg, siteKey_)) {
        LOG_WARN("LinearClient: request for '%s' not sent: the configuration names another team or account.",
                 smatchet::cache_keys::DescribeCacheBackendKey(siteKey_).c_str());
        return AuthResult::Err(TrackerErrorTransportNotSent(
            "The configured Linear team or account has changed, or its API key is not checked yet; nothing was sent."));
    }
    smatchet::linear::LinearRequestAuth auth = ResolveAuth(&cfg);
    return auth.ApiKey.empty() ? AuthResult::Err(TrackerErrorAuth(kApiKeyMissingError))
                               : AuthResult::Ok(std::move(auth));
}

// SMATCHET_DEVIATION(rule=duplication; reason=the Linear and GitHub clients resolve their own credential fields the same way by design (#979); owner=tracker-backend; revisit=never)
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
    // The viewer and its workspace — the cheapest authenticated Linear call.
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

    ViewerAnswer answer = AskViewer(auth, "query { viewer { id } organization { id name urlKey } }");
    if (!answer.Authenticated() && answer.HasErrors && answer.NamedError == TrackerErrorKind::None &&
        (answer.Response.status_code == 200 || answer.Response.status_code == 400)) {
        // GraphQL can drop the whole answer over one field: a workspace that cannot be read must not make a working
        // key look broken.
        answer = AskViewer(auth, "query { viewer { id } }");
    }
    const cpr::Response& resp = answer.Response;
    const long sc = resp.status_code;
    if (answer.Authenticated()) {
        out.Kind = TrackerReachabilityProbeKind::AuthenticatedReachable;
        out.Diagnostic = "HTTP 200";
        out.Account = std::move(answer.Account);
        return out;
    }

    // A transport-shaped failure (HTTP 0 / timeout / DNS) → offline banner. N12 item 13b: the
    // cpr-level signal (status <= 0, or a curl error message) is the transport authority — the
    // old text sniff could misread a GraphQL error BODY mentioning "timeout" (HTTP 200) as an
    // outage and flip the offline banner on a reachable server.
    const std::string transportMsg = resp.error.message.empty() ? answer.ErrorMessage : resp.error.message;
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
    const std::string detail = answer.HasErrors
                                   ? answer.ErrorMessage
                                   : smatchet::linear::ExtractLinearErrorMessage(static_cast<int>(sc), resp.text);
    out.Diagnostic =
        std::string("HTTP ") + std::to_string(sc) + (detail.empty() ? "" : (" (" + RedactHttpBodyForLog(detail) + ")"));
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
    // 250 is the most Linear returns for one page; the picker has no use for more teams than that.
    const Result<nlohmann::json, TrackerError> listed = smatchet::linear::PostLinearObjectQuery(
        auth, "query { teams(first: 250) { nodes { id key name } } }", nlohmann::json::object(), "teams");
    if (!listed) {
        TrackerError error = listed.error();
        error.Detail = "Listing Linear teams failed: " + error.Detail;
        LOG_ERROR("LinearClient::ListProjects: %s", error.Detail.c_str());
        return ProjectListResult::Err(std::move(error));
    }
    const nlohmann::json::const_iterator nodes = listed.value().find("nodes");
    if (nodes == listed.value().end() || !nodes->is_array()) {
        return ProjectListResult::Err(TrackerErrorParse("The Linear team list was not an array."));
    }
    std::vector<RemoteProject> out;
    for (const nlohmann::json& node : *nodes) {
        if (!node.is_object()) {
            continue;
        }
        RemoteProject p;
        p.id = smatchet::linear::StringOrEmpty(node, "id");
        p.key = smatchet::linear::StringOrEmpty(node, "key");
        p.displayName = smatchet::linear::StringOrEmpty(node, "name");
        out.push_back(std::move(p));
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
    if (NamesItsIssues(cfg.JqlQuery)) {
        return smatchet::tracker::FetchThroughStream(*this, outFullSyncCompleted, &cfg, nullptr, outFetchError,
                                                     outWarning, outFetchErrorStructured);
    }
    const Result<smatchet::linear::LinearRequestAuth, TrackerError> site = SiteAuth(cfg); // issue #979 — live cfg
    if (!site) {
        if (outFetchError) {
            *outFetchError = site.error().Detail;
        }
        if (outFetchErrorStructured) {
            *outFetchErrorStructured = site.error();
        }
        return {};
    }
    const smatchet::linear::LinearRequestAuth& auth = site.value();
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
    const Result<smatchet::linear::LinearRequestAuth, TrackerError> site = SiteAuth(cfg); // issue #979 — live cfg
    if (!site) {
        summary.Error = site.error();
        summary.FetchError = summary.Error.Detail;
        return summary;
    }
    const smatchet::linear::LinearRequestAuth& auth = site.value();
    const named_view::NamedView named = named_view::ReadNamedView("Linear", cfg.JqlQuery);
    if (named.Kind != named_view::NamedViewKind::NotNamed) {
        named_view::PublishNamedIssues(named.Keys, ReadNamedIssues(auth, cfg, named, shouldCancel), onBatch, summary);
        return summary;
    }

    const std::string viewQuery = ActiveViewQueryFromStore(viewsOverride, cfg);
    smatchet::tracker::StreamedPageEmitter emitter("LinearClient", onBatch, shouldCancel);
    smatchet::linear::FetchIssuesViaGraphQl(
        auth.ApiUrl, auth.ApiKey, cfg.LinearTeamId, cfg.LinearTeamKey, viewQuery, &summary.FullSyncCompleted,
        &summary.FetchError, &summary.Warning,
        [&emitter](const std::vector<CachedTicket>& page, bool isLast) { emitter.Emit(page, isLast); }, &summary.Error,
        shouldCancel);
    emitter.Finish(summary);
    return summary;
}

// SMATCHET_DEVIATION(rule=duplication; reason=interface-mandated override-signature symmetry across independent backend clients; owner=tracker-backend; revisit=never)
Result<std::vector<CachedTicket>, TrackerError>
LinearClient::FetchIssuesForKeys(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                                 const ViewsStore& views) {
    return FetchIssuesForKeysCancellable(cfg, issueKeys, views, CancelCallback());
}

Result<std::vector<CachedTicket>, TrackerError>
LinearClient::FetchIssuesForKeysCancellable(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                                            const ViewsStore& /*views*/, const CancelCallback& shouldCancel) {
    // Issue #979 — live-cfg credentials. Each key names its team, so the configured one isn't consulted here.
    using KeysResult = Result<std::vector<CachedTicket>, TrackerError>;
    const Result<smatchet::linear::LinearRequestAuth, TrackerError> auth = SiteAuth(cfg);
    return auth ? smatchet::linear::FetchIssuesForKeysViaGraphQl(auth.value(), issueKeys, shouldCancel)
                : KeysResult::Err(auth.error());
}

Result<std::vector<CachedTicket>, TrackerError> LinearClient::FetchChildrenOfKeysReportingTruncation(
    const TrackerConfig& cfg, const std::vector<std::string>& parentKeys, const ViewsStore& /*views*/,
    const CancelCallback& shouldCancel, bool& truncated) {
    truncated = false;
    const Result<smatchet::linear::LinearRequestAuth, TrackerError> auth = SiteAuth(cfg);
    if (!auth) {
        return Result<std::vector<CachedTicket>, TrackerError>::Err(auth.error());
    }
    return smatchet::linear::FetchChildrenOfKeysViaGraphQl(auth.value(), parentKeys, shouldCancel, truncated);
}

Result<std::vector<CachedTicket>, TrackerError>
LinearClient::FetchIssuesChangedSince(const TrackerConfig& cfg, const ViewsStore& views, std::chrono::seconds window,
                                      const std::vector<std::string>& /*salientFields*/) {
    const Result<smatchet::linear::LinearRequestAuth, TrackerError> auth = SiteAuth(cfg);
    if (!auth) {
        return Result<std::vector<CachedTicket>, TrackerError>::Err(auth.error());
    }
    const named_view::NamedView named = named_view::ReadNamedView("Linear", cfg.JqlQuery);
    if (named.Kind != named_view::NamedViewKind::NotNamed) {
        return named_view::RowsForMonitor(ReadNamedIssues(auth.value(), cfg, named, nullptr));
    }
    const std::string since =
        smatchet::IsoSinceFromWindow(TimeNowPure::NowUnixSeconds(), static_cast<std::int64_t>(window.count()));
    return smatchet::linear::FetchWholeViewViaGraphQl(auth.value(), cfg.LinearTeamId, cfg.LinearTeamKey,
                                                      ActiveViewQueryFromStore(&views, cfg), since, /*keysOnly=*/false);
}

Result<std::vector<std::string>, TrackerError> LinearClient::FetchIssueKeysForView(const TrackerConfig& cfg,
                                                                                   const ViewsStore& views) {
    if (NamesItsIssues(cfg.JqlQuery)) {
        return Result<std::vector<std::string>, TrackerError>::Err(named_view::FixedListError());
    }
    const Result<smatchet::linear::LinearRequestAuth, TrackerError> auth = SiteAuth(cfg);
    if (!auth) {
        return Result<std::vector<std::string>, TrackerError>::Err(auth.error());
    }
    return smatchet::tracker::KeysOfRows(smatchet::linear::FetchWholeViewViaGraphQl(
        auth.value(), cfg.LinearTeamId, cfg.LinearTeamKey, ActiveViewQueryFromStore(&views, cfg),
        /*updatedSince=*/std::string(), /*keysOnly=*/true));
}

Result<bool, TrackerError> LinearClient::ProbeIssueExists(const TrackerConfig& cfg, const std::string& issueKey) {
    const Result<smatchet::linear::LinearRequestAuth, TrackerError> auth = SiteAuth(cfg);
    return auth ? smatchet::linear::IssueExistsViaGraphQl(auth.value(), issueKey)
                : Result<bool, TrackerError>::Err(auth.error());
}

Result<std::vector<TrackerFieldChange>, TrackerError>
LinearClient::FetchIssueFieldChanges(const TrackerConfig& cfg, const std::vector<std::string>& issueKeys,
                                     const CancelCallback& shouldCancel) {
    const Result<smatchet::linear::LinearRequestAuth, TrackerError> auth = SiteAuth(cfg);
    return auth ? smatchet::linear::FetchFieldChangesViaGraphQl(auth.value(), issueKeys, shouldCancel)
                : Result<std::vector<TrackerFieldChange>, TrackerError>::Err(auth.error());
}

std::string LinearClient::ResolveDisplayValue(const std::string& fieldId, const TrackerField* field,
                                              const std::string& value) const {
    if (fieldId == "description") {
        return WithKnownMentions(value); // as it is sent and will be read back
    }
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

std::string LinearClient::BuildBrowseUrl(const TrackerConfig& cfg, const std::string& issueKey) const {
    // The issue's own `url` (LinearIssueMappingPure stores it in fieldValues["url"]) is the better link, and the
    // callers that hold the row use it first. This is the answer for a key alone; without a workspace address in
    // Preferences there is none, and a guessed link would open the wrong page.
    return smatchet::linear::BuildLinearIssueUrl(cfg.LinearWorkspaceUrl, issueKey);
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
    Result<nlohmann::json, TrackerError> team = smatchet::linear::PostLinearObjectQuery(auth, query, variables, "team");
    if (!team) {
        LOG_ERROR("LinearClient::FetchFieldCatalog: %s", team.error().Detail.c_str());
    }
    return team;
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

Result<std::string, TrackerError> LinearClient::ResolveTeamId(const smatchet::linear::LinearRequestAuth& auth,
                                                              const TrackerConfig& cfg,
                                                              const std::string& teamKeyOrId) const {
    using TeamResult = Result<std::string, TrackerError>;
    const bool configuredTeam =
        teamKeyOrId.empty() || teamKeyOrId == cfg.LinearTeamId || EqualsIgnoreCaseAscii(teamKeyOrId, cfg.LinearTeamKey);
    if (configuredTeam && !cfg.LinearTeamId.empty()) {
        return TeamResult::Ok(cfg.LinearTeamId);
    }
    const std::string& wanted = teamKeyOrId.empty() ? cfg.LinearTeamKey : teamKeyOrId;
    if (wanted.empty()) {
        return TeamResult::Err(TrackerErrorInvalidRequest(
            "no Linear team configured (set Preferences > Tracker > Backend & credentials > Team Key, or Team)"));
    }
    if (IsUuid(wanted)) {
        return TeamResult::Ok(wanted);
    }
    nlohmann::json variables = nlohmann::json::object();
    variables["key"] = wanted;
    const Result<nlohmann::json, TrackerError> teams = smatchet::linear::PostLinearObjectQuery(
        auth, "query($key:String!){ teams(first:1, filter:{ key:{ eqIgnoreCase:$key } }){ nodes{ id key } } }",
        variables, "teams");
    if (!teams) {
        TrackerError error = teams.error();
        error.Detail = "Looking up the Linear team '" + wanted + "' failed: " + error.Detail;
        return TeamResult::Err(std::move(error));
    }
    const nlohmann::json::const_iterator nodes = teams.value().find("nodes");
    if (nodes == teams.value().end() || !nodes->is_array()) {
        return TeamResult::Err(TrackerErrorParse("Linear team lookup returned an unreadable answer."));
    }
    for (const nlohmann::json& node : *nodes) {
        std::string id = smatchet::linear::StringOrEmpty(node, "id");
        if (!id.empty() && EqualsIgnoreCaseAscii(smatchet::linear::StringOrEmpty(node, "key"), wanted)) {
            return TeamResult::Ok(std::move(id));
        }
    }
    return TeamResult::Err(TrackerErrorInvalidRequest("Linear team '" + wanted + "' was not found."));
}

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
    const Result<std::string, TrackerError> resolvedTeam = ResolveTeamId(auth, cfg, projectKey);
    if (!resolvedTeam) {
        return CatalogResult::Err(resolvedTeam.error());
    }
    const std::string& teamId = resolvedTeam.value();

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
